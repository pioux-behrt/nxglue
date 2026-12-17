// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/maxwell/translate.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Parts are ported from Ryujinx.Graphics.Shader (MIT, Copyright (c) Ryujinx Team and Contributors:
// third_party/ryujinx-LICENSE.txt); each such part names its Ryujinx source. See THIRD_PARTY.md.
// Maxwell (SM 5.x) shader binary -> Metal Shading Language, or Vulkan GLSL (key->glsl; contract in shader.h).
//
// The binary is an NVN header (0x30), the shader program header (SPH, 0x50; graphics stages), then
// instructions in groups of four 64-bit words (one scheduling word + three instructions).
// Registers are emitted as `uint` variables; float ops use as_type<> conversions. Shaders with
// branches become a `switch (pc)` state machine with explicit SSY/PBK/PCNT stacks.
//
// GLSL: the instruction body is generated in the MSL spelling and converted by glsl_rewrite() (a token-aware
// pass: as_type<T>() -> as_u/as_f overloads, float4 -> vec4, ulong -> uint64_t, char()/short() casts -> sx8/sx16,
// in.x / out.x stage I/O -> GLSL globals and built-ins), helpers with MSL names (saturate, fmin, clz, mulhi, ...)
// are defined in the GLSL prelude, and the structurally different constructs (texture lookups, global memory,
// half-float packing, subgroup shuffles, barriers, discard, declarations and entry point) are emitted per dialect.
// The MSL text is byte-identical to the MSL-only translator (tools/test_translate.c checks it).
#if defined(_WIN32)
#include <malloc.h>  // alloca
#endif
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader.h"
#include "../host.h"  // (last: gfx-host host services)

uint64_t maxwell_gmem_base, maxwell_gmem_size;
uint32_t maxwell_gmem_chunk_shift;  // 0: one buffer for the whole heap (GLSL; shader.h)
bool maxwell_gmem_lazy;
bool maxwell_gmem_fs_miss;
bool maxwell_glsl_stack_vars = true;
bool maxwell_glsl_structured;  // static stacks + structured control flow by default (exec.c: Mali, Adreno)
bool maxwell_glsl_depth_fragz = true;  // (shader.h; exec.c: NXGLUE_DEBUG_FEATURE=fs_depth_fragz) a depth output that is gl_FragCoord.z left out
_Atomic unsigned maxwell_depth_fragz_dropped;
bool maxwell_glsl_fast_minmax;  // the GPU's min / max / clamp for fmin / fmax / saturate (exec.c: Android)
bool maxwell_glsl_i2f_rne;  // 32-bit I2F rounded to nearest even by hand (shader.h; exec.c: GFXHOST_I2F_RNE, Turnip)
bool maxwell_glsl_quad_deriv;  // fragment quad xor shuffles through derivatives (exec.c: no fragment subgroup shuffles)
int maxwell_glsl_gather_nudge_bits;  // gathers + half a subtexel (shader.h; exec.c: the NXGLUE_DEBUG_FEATURE=gather_nudge policy)
uint32_t maxwell_subgroup_lane_stages = ~0u;  // (shader.h) stages with basic subgroup operations; exec.c: the device's
uint32_t maxwell_subgroup_shuffle_stages = ~0u;  // (shader.h) stages with subgroup shuffles; exec.c: the device's
uint32_t maxwell_subgroup_quad_stages;  // (shader.h) stages with subgroup quad operations; exec.c: the device's (else none)
bool maxwell_glsl_push;  // c1 inlined + push constants by default (exec.c: Mali, Adreno)
bool maxwell_vertex_stores = true;      // (shader.h) RED / ATOM in vertex-pipeline stages: exec.c, the device's feature
bool maxwell_storage_images = true;     // (shader.h) SUST.B: the runtime has the storage-image path
bool gfxhost__mx_no_scaled_stores = false;  // (shader.h) true: SUST.B stores as written (the runtime binds no scaled image)
bool maxwell_pool_textures;             // (shader.h) Tier C bindless lookups through the pool set
uint32_t maxwell_vs_uint_outs;          // (shader.h) vertex: varyings written as flat uvec4 (a pool handle's)
const MaxwellXfb *maxwell_xfb;          // (shader.h) vertex: the program's transform feedback layout (key->xfb)
uint32_t maxwell_subgroup_vote_stages = ~0u;  // (shader.h) stages with subgroup vote + ballot; exec.c: the device's
const uint8_t *maxwell_const_data;
uint32_t maxwell_const_size;
bool maxwell_gmem_mirror;  // (shader.h)
uint32_t maxwell_cs_shared_bytes;      // (shader.h)
uint32_t maxwell_cs_shared_max = 32768;  // (shader.h)
bool maxwell_gmem_ssbo;    // (shader.h)
const uint8_t *maxwell_dbg_code;
uint32_t maxwell_dbg_pc;
int maxwell_dbg_reg;
const uint8_t *maxwell_dbg_vs;

#define RZ 255
#define LMEM_WORDS 256  // local memory per invocation (1 KB)
#define PT 7

typedef struct {
    char *buf;
    size_t len, cap;
} Str;

static void sp(Str *s, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (s->len + n + 1 > s->cap) {
        s->cap = (s->len + n + 1) * 2;
        s->buf = realloc(s->buf, s->cap);
    }
    vsnprintf(s->buf + s->len, n + 1, fmt, ap2);
    va_end(ap2);
    s->len += n;
}

typedef struct {
    const uint8_t *code;   // first instruction group
    size_t ninsts;         // number of 8-byte words to scan
    int stage;
    const ShaderKey *key;
    ShaderInfo *info;
    Str body;
    uint8_t reg_used[256];
    uint8_t pred_used[8];
    uint32_t in_attr_mask, out_attr_mask;
    uint32_t vs_in_comp[32];
    bool uses_branches, uses_cc, uses_local, uses_vid, uses_iid, uses_frag_coord, uses_front_facing, uses_lane;
    bool uses_rscale;  // resolution-scale table (fragment/compute only)
    uint32_t flat_mask;           // fragment inputs using constant (flat) interpolation
    uint32_t noperspective_mask;  // fragment inputs using pass (linear) interpolation
    uint32_t omap_target, omap_depth;
    bool depth_fragz;  // (fs_depth_fragz) the depth output register only ever holds gl_FragCoord.z: no gl_FragDepth
    int tex_slot[8192 + 64];      // texture index -> Metal slot + 1 (from 8192: the bindless handles, btex)
    bool tex_weak[64];            // slot type only guessed (from a size query): the next sample decides
    bool fail;
    bool branchy;  // program uses the pc state machine
    int ipa_mode;  // interpolation mode of the IPA being translated (-1 for plain loads)
    int ipa_mul;   // its multiplier register (mode 1: the result is the "pass" value attr/w times this register)
    // GLSL (fields kept last: the MSL path's layout, including its out-of-range reg_used writes, is unchanged)
    bool glsl;               // emit Vulkan GLSL: dialect-specific constructs here, the rest via glsl_rewrite()
    bool shfl_used;          // a SHFL went through nvx_shfl (shfl_segment): the helper goes in the prelude
    bool quad_deriv_used;    // (GLSL, maxwell_glsl_quad_deriv) a quad swap was emitted: its helpers go in the prelude
    bool quad_swap_used;     // (GLSL, quad_swap_fn) a subgroupQuadSwap* was emitted: GL_KHR_shader_subgroup_quad
    bool nan_zero_used;      // (GLSL) a lookup took its float coordinates through nvnz() (glsl_nan_zero): the helper goes in the prelude
    bool uses_gmem_store;    // STG present: the gmem buffer is not readonly
    uint32_t cbuf_need[18];  // highest constant vec4 index + 1 per cbuf (array size of the GLSL block)
    // GLSL, NXGLUE_DEBUG_FEATURE=static_stacks: every SYNC / BRK / CONT's target resolved at translation time
    // (static_stacks_resolve): the pops become plain jumps and the SSY / PBK / PCNT stacks go away
    bool static_stacks;
    // the program pushes more than one of SSY / PBK / PCNT: stack entries carry the other stacks' depths (stack_push)
    bool mixed_flow;
    bool structured;       // NXGLUE_DEBUG_FEATURE=structure: branches as nested if / else / do-while (ast_*), no pc state machine
    int struct_vars;       // its goto flags g0.. (GotoElimination)
    uint32_t *pop_target;  // per instruction word: the pc a SYNC / BRK / CONT goes to
    // NXGLUE_DEBUG_FEATURE=gmem_ssbo (maxwell_gmem_ssbo, vertex / fragment): per instruction word, the storage slot an LDG's
    // address comes from (gss_plan; -1: none), the slots used, and whether every global access is such a load
    int8_t *gss_slot;
    uint16_t gss_used;
    bool gss_only;
    int lmem_words;        // the local memory array's size in words (lmem_size; MSL: always LMEM_WORDS)
    bool uses_shared;      // (GLSL compute) LDS / STS / ATOMS: the workgroup's `shared uint smem[smem_words]`
    uint8_t img_side;      // (emit_sust, sust_classify) storage images with a store that isn't per pixel: no direct store
    struct { uint32_t at; uint16_t kna; } sc_pend[32];  // (emit_sust -> glsl_finish) stores the block test didn't prove: body
    int sc_npend;                                         // offset, image << 10 | ncoords << 8 | first coordinate register
    int smem_words;        // (smem_size: a power of two; the accesses wrap at it)
    // GLSL: each BRX whose jump table was read (brx_table_labels): its targets, so that static_stacks_resolve can walk
    // through it and the structured program can branch on its value (struct_blocks)
    struct BrxTab { size_t at; int n; uint32_t t[256]; bool ahead; size_t ldc; } *brx;  // (ahead: struct_blocks' dispatch
                                                                                   // form; ldc: the table load's word)
    int nbrx;
    bool uses_brx_t;       // the structured program's brx_t<k> (a BRX's computed target), k < brx_vars
    int brx_vars;
    bool tex_lod_only[64];  // slot type set by a TMML alone: shadow or not is still open (tex_slot_lod)
    bool cc_tests, cc_vc;      // a BRA / EXIT tests the flags (cc_tested); a .CC write that sets C / V too (IADD, XMAD)
    bool cc_capture, cc_captured, uses_ccv, uses_ccb;  // emit_insn: the next set_reg's value is the flags' source
    bool cc_ext;                                        // (cc_take: an extended add, Z chains)
    // bindless textures (bindless_src): the program, its labels and the instruction being translated
    const uint64_t *xcode;
    const uint8_t *xlabel;
    size_t xend;
    uint32_t xpc;
    int nbtex;
    struct { uint8_t cb; uint32_t off; } btex[64];  // pseudo index 8192 + k: a handle at c[cb][off] (cb != 2)
    // AL2P (attribute address = Ra + imm): per register, the immediate + 1 of the AL2P that last wrote it (0: none
    // since). Only narrows the candidates of an indexed read (attr_load_indexed); set_reg clears it.
    int16_t al2p_imm[256];
    uint32_t omap_bcast;  // fragment, MRT off (SPH word 0 bit 14 clear): targets 1-7 that get target 0's colour, 4 bits each
    bool tex_queried[64];  // a TXQ reads the slot (GLSL: textureQueryLevels, which a multisample sampler doesn't take;
                           // glsl_finish gives such a slot its one level)
    uint16_t gatom_ops;    // RED / ATOM: the heap atomics used (1 << GA_*), for the prelude's GMA_* (gatom_prelude)
    bool uses_sample_id, uses_sample_mask;  // PIXLD.MY_INDEX / PIXLD.COVMASK
    bool uses_ballot;      // VOTE: GL_KHR_shader_subgroup_ballot
    // pool lookups (maxwell_pool_textures, pool_slot): slot s's handle is the register's value, captured in ph<s>
    // before each lookup; one slot per (writer word, register, type, shadow)
    struct { size_t wj; uint8_t h; } pslot[64];
    uint32_t ipa_nonflat_mask;  // fragment inputs read by an IPA other than .CONSTANT, or saturated
    uint32_t handle_in_mask;    // fragment inputs a pool handle is loaded from (IPA .CONSTANT)
    // handle arms (GLSL, bindless_arms): a bindless handle that reaches its use over a label, traced back along every
    // path. The flow predecessors, built at the first such trace (bl_flow 1; -1: flow it can't follow), CSR by word
    int bl_flow;
    uint32_t *bl_pidx, *bl_pred, *bl_pop;  // (bl_pop: pop targets of its own when pop_target is NULL)
    // a lookup whose paths bring 2+ constant handles (bindless_slot): emit_insn emits it once per arm, under
    // hsel<h> == the arm's source (cb << 16 | offset), which the arms' loads set (hplan: their words, 2nd pass)
    int bl_nsel, bl_force;
    uint8_t bl_sel_h;
    struct { uint8_t cb; uint32_t off; } bl_sel[16];
    struct HselPlan *hplan;
    uint8_t hsel_used[256];
} Ctx;
// The handle loads that set hsel<h> (emitted after word j). Found in a first pass, used in a second (maxwell_translate)
typedef struct { uint32_t j, v; uint8_t h; } HselW;
typedef struct HselPlan { HselW *w; int n, cap; bool ready; } HselPlan;
typedef struct BrxTab BrxTab;

static uint64_t bits(uint64_t w, int lo, int n) { return (w >> lo) & ((n == 64) ? ~0ull : ((1ull << n) - 1)); }
static int64_t sbits(uint64_t w, int lo, int n) {
    int64_t v = (int64_t)bits(w, lo, n);
    return (v & (1ll << (n - 1))) ? v - (1ll << n) : v;
}

static void fail(Ctx *c, const char *fmt, ...) {
    if (c->fail) return;
    c->fail = true;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->info->error, sizeof c->info->error, fmt, ap);
    va_end(ap);
}

// Branch targets may point at a scheduling word; execution continues at the next instruction.
static uint32_t norm_target(int64_t t) {
    if (t >= 0 && ((t / 8) % 4) == 0) t += 8;
    return (uint32_t)t;
}

// ------------------------------------------------------------------ operands
static const char *reg(Ctx *c, int r, char *buf) {
    if (r == RZ) return "0u";
    c->reg_used[r] = 1;
    sprintf(buf, "r%d", r);
    return buf;
}

#define R(r) reg(c, (r), alloca(16))
#define F(expr) fmt_f(alloca(512), (expr))
static char *fmt_f(char *b, const char *e) { sprintf(b, "as_type<float>(%s)", e); return b; }

static const char *pred(Ctx *c, int p, bool neg, char *buf) {
    if (p == PT) return neg ? "false" : "true";
    c->pred_used[p] = 1;
    sprintf(buf, "%sp%d", neg ? "!" : "", p);
    return buf;
}
#define P(p, n) pred(c, (p), (n), alloca(16))

static const char *cbuf_ref(Ctx *c, int idx, int64_t off, const char *dyn, char *buf) {
    // c1, statically indexed (GLSL, NXGLUE_DEBUG_FEATURE=inline_c1=1): the shader's own compiler constants never change, so the
    // value itself instead of a uniform buffer load - which on Mesa's PanVK is a memory load every time (it keeps no
    // uniform buffer words in the fast uniform registers, unlike ARM's driver), in the light loops too
    static int inl = -1;
    if (inl < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:inline_c1"); inl = e ? atoi(e) != 0 : maxwell_glsl_push; }
    if (inl && c->glsl && idx == 1 && !dyn && maxwell_const_data && off >= 0 && (off & 3) == 0 && off + 4 <= (int64_t)maxwell_const_size) {
        uint32_t v;
        memcpy(&v, maxwell_const_data + off, 4);
        sprintf(buf, "0x%08xu", v);
        return buf;
    }
    c->info->cbuf_mask |= 1u << idx;
    if (idx == 0) {  // a storage buffer binding: which slot (any, when indexed with a register)
        if (dyn) c->info->ssbo_read = 0xFFFF;
        else if (off >= 0x110 && off < 0x210) c->info->ssbo_read |= (uint16_t)(1u << ((off - 0x110) >> 4));
        else if (off >= 0x510 && off < 0x610) c->info->ssbo_read |= (uint16_t)(1u << ((off - 0x510) >> 4));
    }
    if (off + 16 > (int64_t)c->info->cbuf_size[idx]) c->info->cbuf_size[idx] = (uint32_t)((off + 16 + 255) & ~255);
    if (dyn) c->info->cbuf_dynamic |= 1u << idx;
    if (!dyn && idx < 18 && off >= 0 && (uint32_t)(off >> 4) + 1 > c->cbuf_need[idx]) c->cbuf_need[idx] = (uint32_t)(off >> 4) + 1;
    if (dyn && off < 0) sprintf(buf, "cbr(cb%d, (%s) - %lldu)", idx, dyn, -(long long)off);  // LDC c[i][Ra - k]
    else if (dyn) sprintf(buf, "cbr(cb%d, (%s) + %lldu)", idx, dyn, (long long)off);
    else if (off < 0) sprintf(buf, "0u");  // c[i][RZ - k]: wraps past the 64 KiB window, reads 0
    else sprintf(buf, "cb%d[%lld][%lld]", idx, (long long)(off >> 4), (long long)((off >> 2) & 3));
    return buf;
}

// Operand B in its register / constant buffer / immediate forms, selected by the opcode class.
typedef enum { B_REG, B_CBUF, B_IMM } BForm;

static BForm b_form(uint64_t w) {
    uint64_t top = w >> 60;
    if (top == 0x5) return B_REG;
    if (top == 0x4) return B_CBUF;
    return B_IMM;
}

static const char *operand_b(Ctx *c, uint64_t w, bool float_imm, char *buf) {
    switch (b_form(w)) {
    case B_REG: return reg(c, (int)bits(w, 20, 8), buf);
    case B_CBUF: return cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, buf);
    default: {
        uint32_t v = (uint32_t)bits(w, 20, 19) | ((uint32_t)bits(w, 56, 1) << 19);
        if (float_imm) v <<= 12;
        else if (v & 0x80000u) v |= 0xFFF00000u;  // sign-extend 20 bits
        sprintf(buf, "0x%08xu", v);
        return buf;
    }
    }
}
#define B(fi) operand_b(c, w, (fi), alloca(128))

// The "C" operand of three-source ops: REG_39, or the cbuf/reg swap form (0x51/0x53/... classes).
static const char *operand_c_for_ffma(Ctx *c, uint64_t w, char *buf, const char **b_out, char *bbuf) {
    uint64_t op8 = w >> 56;
    if ((op8 & 0xF8) == 0x50 && (op8 & 7) != 0) {  // e.g. 0x51: B = REG_39, C = cbuf
        *b_out = reg(c, (int)bits(w, 39, 8), bbuf);
        return cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, buf);
    }
    *b_out = operand_b(c, w, true, bbuf);
    return reg(c, (int)bits(w, 39, 8), buf);
}

// A .CC add that keeps its own carry block: its sum `v` (in scope there) is the flags' source; ext: .X
static void cc_take(Ctx *c, const char *v, bool ext) {
    if (!c->cc_capture || c->cc_captured) return;
    c->cc_captured = c->uses_ccv = true;
    c->cc_ext = ext;
    sp(&c->body, "      ccv = %s;\n", v);
}
static void set_reg(Ctx *c, int r, const char *expr) {
    if (c->cc_capture && !c->cc_captured) {  // a .CC write: the result (even to RZ) is the flags' source
        c->cc_captured = c->uses_ccv = true;
        sp(&c->body, "    ccv = %s;\n", expr);
        expr = "ccv";
    }
    if (r == RZ) return;
    c->reg_used[r] = 1;
    c->al2p_imm[r] = 0;
    sp(&c->body, "    r%d = %s;\n", r, expr);
}

static const char *fneg_abs(const char *e, bool neg, bool abs_, char *buf) {
    if (abs_ && neg) sprintf(buf, "(-abs(%s))", e);
    else if (abs_) sprintf(buf, "abs(%s)", e);
    else if (neg) sprintf(buf, "(-%s)", e);
    else return e;
    return buf;
}
#define NA(e, n, a) fneg_abs((e), (n), (a), alloca(600))

static const char *fresult(const char *e, bool sat, char *buf) {
    if (sat) sprintf(buf, "as_type<uint>(saturate(%s))", e);
    else sprintf(buf, "as_type<uint>(%s)", e);
    return buf;
}
#define FRES(e, sat) fresult((e), (sat), alloca(700))

static const char *cmp_op(int op) {
    static const char *const ops[] = {"false", "<", "==", "<=", ">", "!=", ">=", "num", "nan",
                                      "<", "==", "<=", ">", "!=", ">=", "true"};
    return ops[op & 15];
}

// float comparison including unordered variants
static void fcmp_expr(char *out, int op, const char *a, const char *b) {
    switch (op) {
    case 0: strcpy(out, "false"); break;
    case 15: strcpy(out, "true"); break;
    case 7: sprintf(out, "(!isnan(%s) && !isnan(%s))", a, b); break;
    case 8: sprintf(out, "(isnan(%s) || isnan(%s))", a, b); break;
    default:
        if (op < 7) sprintf(out, "(%s %s %s)", a, cmp_op(op), b);
        else sprintf(out, "((%s %s %s) || isnan(%s) || isnan(%s))", a, cmp_op(op), b, a, b);
    }
}

static const char *bool_op(int op) { return op == 0 ? "&&" : op == 1 ? "||" : "!="; }

static void icmp_expr(char *out, int op, const char *a, const char *b, bool is_signed) {
    static const char *const ops[] = {"false", "<", "==", "<=", ">", "!=", ">=", "true"};
    if (op == 0) strcpy(out, "false");
    else if (op == 7) strcpy(out, "true");
    else if (is_signed) sprintf(out, "(int(%s) %s int(%s))", a, ops[op], b);
    else sprintf(out, "(%s %s %s)", a, ops[op], b);
}

// ------------------------------------------------------------------ attributes
// Maxwell attribute space: 0x70 position, 0x80 + 16*i generic attribute i, 0x2F8 instance id,
// 0x2FC vertex id, 0x3FC front facing, 0x6C point size.
static void attr_expr(Ctx *c, uint32_t addr, char *e) {
    if (c->stage == STAGE_VERTEX) {
        if (addr >= 0x80 && addr < 0x280) {
            int a = (addr - 0x80) >> 4, comp = (addr >> 2) & 3;
            c->in_attr_mask |= 1u << a;
            c->vs_in_comp[a] |= 1u << comp;
            int kind = c->key ? c->key->attr_kind[a] : 0;
            if (kind == 0) sprintf(e, "as_type<uint>(in.a%d[%d])", a, comp);
            else sprintf(e, "as_type<uint>(in.a%d[%d])", a, comp);
        } else if (addr == 0x2F8) { c->uses_iid = true; strcpy(e, "iid"); }
        else if (addr == 0x2FC) { c->uses_vid = true; strcpy(e, "vid"); }
        else { sprintf(e, "0u /* attr %#x */", addr); }
    } else if (c->stage == STAGE_FRAGMENT) {
        if (addr >= 0x70 && addr < 0x80) {
            c->uses_frag_coord = true;
            int comp = (addr >> 2) & 3;
            if (comp == 0 && c->key && c->key->flip_x) {  // mirror mode's composite: x mirrored (rscale[65].x = width)
                c->uses_rscale = true;
                strcpy(e, "as_type<uint>(rscale[65][0] - (in.pos[0] - rscale[0][2]) / rscale[0][0])");
            } else if (comp < 2) {  // guest pixel units: the render target may be allocated larger
                c->uses_rscale = true;
                sprintf(e, "as_type<uint>((in.pos[%d] - rscale[0][%d]) / rscale[0][%d])", comp, comp + 2, comp);
            } else {
                sprintf(e, "as_type<uint>(in.pos[%d])", comp);
            }
        } else if (addr >= 0x80 && addr < 0x280) {
            int a = (addr - 0x80) >> 4, comp = (addr >> 2) & 3;
            // (MSL: a mask of 0 means unknown. GLSL: the renderer always passes the vertex shader's outputs, and
            // Vulkan requires every fragment input to be a vertex output, so 0 means none.)
            if (c->key && (c->key->vs_out_mask || c->key->glsl) && !(c->key->vs_out_mask & (1u << a))) {
                strcpy(e, comp == 3 ? "0x3f800000u" : "0u");  // not provided by the vertex shader
            } else {
                c->in_attr_mask |= 1u << a;
                // IPA "pass" yields attr/w (the shader multiplies by w itself); Metal gives attr. "multiply" is the
                // pass value times a register - usually w (from the pass of position w: Metal's attr again), but a
                // shader may pass its own (the Mysterious Woods mist: 1/(v4.w * pos.w), a projective screen lookup)
                // A screen-linear input (the SPH's interpolation type, noperspective_mask) has no 1/w in it: pass is
                // the attribute itself, multiply is that times the register.
                if (c->noperspective_mask & (1u << a)) {
                    char mb[16];
                    if (c->ipa_mode == 1 && c->ipa_mul != RZ) sprintf(e, "as_type<uint>(in.v%d[%d] * as_type<float>(%s))", a, comp, reg(c, c->ipa_mul, mb));
                    else sprintf(e, "as_type<uint>(in.v%d[%d])", a, comp);
                } else if (c->ipa_mode == 0) sprintf(e, "as_type<uint>(in.v%d[%d] * in.pos.w)", a, comp);
                else if (c->ipa_mode == 1 && c->ipa_mul != RZ) {
                    char mb[16];
                    sprintf(e, "as_type<uint>(in.v%d[%d] * in.pos.w * as_type<float>(%s))", a, comp, reg(c, c->ipa_mul, mb));
                } else sprintf(e, "as_type<uint>(in.v%d[%d])", a, comp);
            }
        } else if (addr == 0x3FC) { c->uses_front_facing = true; strcpy(e, "(front_facing ? 0xFFFFFFFFu : 0u)"); }
        else if (addr == 0x2E0 || addr == 0x2E4) { sprintf(e, "as_type<uint>(point_coord[%d])", (addr >> 2) & 1); }
        else { sprintf(e, "0u /* attr %#x */", addr); }
    } else {
        sprintf(e, "0u /* attr %#x */", addr);
    }
}

static void attr_load(Ctx *c, int dst, uint32_t addr, const char *idx) {
    char e[256];
    if (idx) { fail(c, "indexed attribute load"); return; }
    attr_expr(c, addr, e);
    set_reg(c, dst, e);
}

// An attribute read whose byte address is a register (IPA.idx in a fragment shader, ALD with Ra and no immediate in
// a vertex shader: Ryujinx InstEmitAttribute Ipa / Ald "Phys", MIT). The address is normally an AL2P result: e.g.
// idx = c[3][k] << 4; AL2P r, idx, 0x80; IPA.idx r: a texcoord set chosen by a material uniform. The value is a select over the generic attributes it can name: the inputs the vertex shader
// provides (fragment) or attributes 0-15 (vertex: unbound ones read (0,0,0,1) from the zero stream). When the
// register comes straight from an AL2P, only its component and the vectors from its base on are candidates.
// Cost: every candidate input is declared and read; programs without such reads are unchanged.
static void attr_load_indexed(Ctx *c, int dst, int ra) {
    uint32_t vecs;
    if (c->stage == STAGE_FRAGMENT) vecs = c->key && c->key->glsl ? c->key->vs_out_mask : 0xFFFFFFFFu;
    else if (c->stage == STAGE_VERTEX) vecs = 0xFFFFu;
    else { fail(c, "indexed attribute load in stage %d", c->stage); return; }
    uint32_t comps = 0xF;
    int t = ra != RZ ? c->al2p_imm[ra] - 1 : -1;
    if (t >= 0x80 && t < 0x280) {
        comps = 1u << ((t >> 2) & 3);
        vecs &= ~((1u << ((t - 0x80) >> 4)) - 1);
    }
    char rb[16];
    const char *a = ra == RZ ? "0u" : reg(c, ra, rb);
    Str e = {0};
    int n = 0;
    sp(&e, "(");
    for (int v = 0; v < 32; v++) {
        if (!(vecs >> v & 1)) continue;
        for (int k = 0; k < 4; k++) {
            if (!(comps >> k & 1)) continue;
            char x[256];
            uint32_t addr = 0x80 + 16 * v + 4 * k;
            attr_expr(c, addr, x);
            sp(&e, "%s == %#xu ? %s : ", a, addr, x);
            n++;
        }
    }
    sp(&e, "0u)");
    set_reg(c, dst, n ? e.buf : "0u");
    free(e.buf);
}

static void attr_store(Ctx *c, int src, uint32_t addr) {
    char b[16];
    const char *v = reg(c, src, b);
    if (c->glsl && c->stage != STAGE_VERTEX) {  // no vertex outputs in this stage (MSL: undeclared `out`)
        if (addr >= 0x80 && addr < 0x280) c->out_attr_mask |= 1u << ((addr - 0x80) >> 4);
        if (addr == 0x6C) c->info->writes_point_size = true;
        sp(&c->body, "    /* store attr %#x */\n", addr);
        return;
    }
    if (addr >= 0x70 && addr < 0x80) {
        sp(&c->body, "    out.pos[%d] = as_type<float>(%s);\n", (addr >> 2) & 3, v);
    } else if (addr >= 0x80 && addr < 0x280) {
        int a = (addr - 0x80) >> 4;
        c->out_attr_mask |= 1u << a;
        if (c->glsl && ((maxwell_vs_uint_outs >> a) & 1)) sp(&c->body, "    out.v%d[%d] = as_type<uint>(%s);\n", a, (addr >> 2) & 3, v);  // (flat uvec4)
        else sp(&c->body, "    out.v%d[%d] = as_type<float>(%s);\n", a, (addr >> 2) & 3, v);
    } else if (addr == 0x6C) {
        c->info->writes_point_size = true;
        sp(&c->body, "    out.psize = as_type<float>(%s);\n", v);
    } else {
        sp(&c->body, "    /* store attr %#x */\n", addr);
    }
}


// ------------------------------------------------------------------ half precision (SM53)
// Swizzle: 0 H1_H0 (both halves), 1 F32 (one f32 used for both lanes), 2 H0_H0, 3 H1_H1.
// Merge: 0 H1_H0 (pack both), 1 F32 (lane 0 as f32), 2 MRG_H0 (replace low half), 3 MRG_H1 (replace high half).
static const char *hsrc(Ctx *c, const char *v, int swz, bool neg, bool abs_, char *buf) {
    (void)c;
    char t[300];
    sprintf(t, "hx(%s, %du)", v, swz);
    if (abs_ && neg) sprintf(buf, "(-abs(%s))", t);
    else if (abs_) sprintf(buf, "abs(%s)", t);
    else if (neg) sprintf(buf, "(-%s)", t);
    else strcpy(buf, t);
    return buf;
}
#define HS(v, sw, n, ab) hsrc(c, (v), (sw), (n), (ab), alloca(400))

static void hstore(Ctx *c, int d, const char *expr, int merge, bool sat) {
    char t[2048], e[1700];
    if (sat) sprintf(e, "saturate(%s)", expr); else strcpy(e, expr);
    if (d == RZ) return;
    c->reg_used[d] = 1;
    sprintf(t, "hpack(%s, %du, r%d)", e, merge, d);
    set_reg(c, d, t);
}

// immediate halves: 9 bits of each half's top (the low 6 mantissa bits are zero) plus separate signs
static uint32_t himm(uint64_t w) {
    uint32_t lo = ((uint32_t)bits(w, 20, 9) << 6) | ((uint32_t)bits(w, 29, 1) << 15);
    uint32_t hi = ((uint32_t)bits(w, 30, 9) << 6) | ((uint32_t)bits(w, 56, 1) << 15);
    return lo | (hi << 16);
}

static bool emit_half(Ctx *c, uint64_t w) {
    int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8);
    char t[1800], ib[32], cb[256];
    uint16_t op = (uint16_t)(w >> 48);
    // ---- HADD2 / HMUL2 (reg 5d10/5d08, cbuf 7a8x/788x, imm 7a0x/780x, 32I 2c/2a)
    int kind = -1;  // 0 add, 1 mul
    int form = -1;  // 0 reg, 1 cbuf, 2 imm, 3 32i
    if ((op & 0xfff8) == 0x5d10) { kind = 0; form = 0; }
    else if ((op & 0xfff8) == 0x5d08) { kind = 1; form = 0; }
    else if ((op & 0xfe80) == 0x7a80) { kind = 0; form = 1; }
    else if ((op & 0xfe80) == 0x7a00) { kind = 0; form = 2; }
    else if ((op & 0xfe80) == 0x7880) { kind = 1; form = 1; }
    else if ((op & 0xfe80) == 0x7800) { kind = 1; form = 2; }
    else if ((op & 0xfe00) == 0x2c00) { kind = 0; form = 3; }
    else if ((op & 0xfe00) == 0x2a00) { kind = 1; form = 3; }
    if (kind >= 0) {
        int merge, swa, swb = 0;
        bool sat, nega, absa = false, negb = false, absb = false;
        const char *bv;
        if (form == 3) {
            merge = 0; sat = bits(w, 52, 1); swa = (int)bits(w, 53, 2); nega = kind == 0 ? bits(w, 56, 1) : false;
            sprintf(ib, "0x%08xu", (uint32_t)bits(w, 20, 32)); bv = ib;
        } else {
            // field layout per Ryujinx's InstDecoders (InstHadd2*/InstHmul2*)
            merge = (int)bits(w, 49, 2); swa = (int)bits(w, 47, 2); nega = bits(w, 43, 1); absa = bits(w, 44, 1);
            if (form == 0) {
                sat = bits(w, 32, 1); absb = bits(w, 30, 1); swb = (int)bits(w, 28, 2);
                if (kind == 0) negb = bits(w, 31, 1);
                else { nega = bits(w, 31, 1); negb = false; }  // HMUL2 reg: the negate bit is A's at 31
                bv = R((int)bits(w, 20, 8));
            } else if (form == 1) {
                sat = bits(w, 52, 1); negb = kind == 0 ? bits(w, 56, 1) : false; absb = bits(w, 54, 1); swb = 1;
                bv = cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, cb);
            } else {
                sat = bits(w, 52, 1); swb = 0;
                sprintf(ib, "0x%08xu", himm(w)); bv = ib;
            }
        }
        sprintf(t, kind == 0 ? "(%s + %s)" : "(%s * %s)", HS(R(a), swa, nega, absa), HS(bv, swb, negb, absb));
        hstore(c, d, t, merge, sat);
        return true;
    }
    // ---- HFMA2 (reg 5d00, cr 70xx|0x80, rc 60xx|0x80, imm 70xx, 32I 28)
    form = -1;
    if ((op & 0xfff8) == 0x5d00) form = 0;
    else if ((op & 0xf880) == 0x7080) form = 1;  // b = cbuf, c = reg
    else if ((op & 0xf880) == 0x6080) form = 2;  // b = reg, c = cbuf
    else if ((op & 0xf880) == 0x7000) form = 3;  // b = imm, c = reg
    else if ((op & 0xfe00) == 0x2800) form = 4;  // 32I: c = d
    if (form >= 0) {
        int merge, swa = (int)bits(w, 47, 2), swb = 0, swc = 0;
        bool sat, negb, negc;
        const char *bv, *cv;
        char cb2[256];
        switch (form) {  // field layout per Ryujinx's InstDecoders (InstHfma2*); NegA is applied to B (same product)
        case 0:
            merge = (int)bits(w, 49, 2); sat = bits(w, 32, 1); negb = bits(w, 31, 1); negc = bits(w, 30, 1);
            swb = (int)bits(w, 28, 2); swc = (int)bits(w, 35, 2);
            bv = R((int)bits(w, 20, 8)); cv = R((int)bits(w, 39, 8));
            break;
        case 1:  // b = cbuf, c = reg
            merge = (int)bits(w, 49, 2); sat = bits(w, 52, 1); negb = bits(w, 56, 1); negc = bits(w, 51, 1);
            swb = 1; swc = (int)bits(w, 53, 2);
            bv = cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, cb); cv = R((int)bits(w, 39, 8));
            break;
        case 2:  // b = reg (field at 39), c = cbuf
            merge = (int)bits(w, 49, 2); sat = bits(w, 52, 1); negb = bits(w, 56, 1); negc = bits(w, 51, 1);
            swb = (int)bits(w, 53, 2); swc = 1;
            bv = R((int)bits(w, 39, 8)); cv = cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, cb2);
            break;
        case 3:  // b = imm, c = reg
            merge = (int)bits(w, 49, 2); sat = bits(w, 52, 1); negb = false; negc = bits(w, 51, 1);
            swb = 0; swc = (int)bits(w, 53, 2);
            sprintf(ib, "0x%08xu", himm(w)); bv = ib; cv = R((int)bits(w, 39, 8));
            break;
        default:  // 32I: c = d
            merge = 0; sat = false; negb = false; negc = bits(w, 51, 1);
            swa = (int)bits(w, 47, 2); swb = 0; swc = 0;
            sprintf(ib, "0x%08xu", (uint32_t)bits(w, 20, 32)); bv = ib; cv = R(d);
            break;
        }
        sprintf(t, "fma(%s, %s, %s)", HS(R(a), swa, false, false), HS(bv, swb, negb, false), HS(cv, swc, negc, false));
        hstore(c, d, t, merge, sat);
        return true;
    }
    // ---- HSETP2 / HSET2: reg (5d20 / 5d18), cbuf (7e80 / 7c80), imm (7e00 / 7c00). Fields per Ryujinx's InstDecoders
    // (MIT; InstHsetp2R/C/I, InstHset2R/C/I): the cbuf and imm forms have the compare at 49 and .H_AND / .BF at 53; the
    // cbuf operand is one f32 for both lanes (HalfSwizzle.F32), the immediate two halves as HADD2's (himm)
    form = (op & 0xfff8) == 0x5d20 || (op & 0xfff8) == 0x5d18 ? 0 : (op & 0xfc80) == 0x7c80 ? 1 : (op & 0xfc80) == 0x7c00 ? 2 : -1;
    if (form >= 0) {
        bool setp = form == 0 ? (op & 0xfff8) == 0x5d20 : (op & 0xfe00) == 0x7e00;
        const char *x = HS(R(a), (int)bits(w, 47, 2), bits(w, 43, 1), bits(w, 44, 1));
        const char *y;
        if (form == 0) y = HS(R((int)bits(w, 20, 8)), (int)bits(w, 28, 2), bits(w, 31, 1), bits(w, 30, 1));
        else if (form == 1) y = HS(cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, cb), 1, bits(w, 56, 1), setp && bits(w, 54, 1));
        else { sprintf(ib, "0x%08xu", himm(w)); y = HS(ib, 0, false, false); }
        int cop = form == 0 ? (int)bits(w, 35, 4) : (int)bits(w, 49, 4), bop = (int)bits(w, 45, 2);
        bool hand_bf = form == 0 ? bits(w, 49, 1) : bits(w, 53, 1);  // HSETP2 .H_AND, HSET2 .BF
        const char *pp = P((int)bits(w, 39, 3), bits(w, 42, 1));
        char lx[512], ly[512];
        sp(&c->body, "    { float2 hx_ = %s, hy_ = %s; bool pp = %s;\n", x, y, pp);
        fcmp_expr(lx, cop, "hx_.x", "hy_.x");
        fcmp_expr(ly, cop, "hx_.y", "hy_.y");
        sp(&c->body, "      bool l = %s, h = %s;\n", lx, ly);
        if (setp) {
            int pa = (int)bits(w, 3, 3), pb = (int)bits(w, 0, 3);
            if (hand_bf) {  // .H_AND: each half is combined with the predicate first, then they're ANDed
                sp(&c->body, "      l = (l %s pp) && (h %s pp); h = !l;\n", bool_op(bop), bool_op(bop));
                if (pa != PT) { c->pred_used[pa] = 1; sp(&c->body, "      p%d = l;\n", pa); }
                if (pb != PT) { c->pred_used[pb] = 1; sp(&c->body, "      p%d = h;\n", pb); }
            } else {
                if (pa != PT) { c->pred_used[pa] = 1; sp(&c->body, "      p%d = l %s pp;\n", pa, bool_op(bop)); }
                if (pb != PT) { c->pred_used[pb] = 1; sp(&c->body, "      p%d = h %s pp;\n", pb, bool_op(bop)); }
            }
        } else {
            bool bf = hand_bf;
            if (d != RZ) {
                c->reg_used[d] = 1;
                sp(&c->body, "      l = l %s pp; h = h %s pp;\n", bool_op(bop), bool_op(bop));
                sp(&c->body, bf ? "      r%d = (l ? 0x3c00u : 0u) | (h ? 0x3c000000u : 0u);\n"
                                : "      r%d = (l ? 0xFFFFu : 0u) | (h ? 0xFFFF0000u : 0u);\n", d);
            }
        }
        sp(&c->body, "    }\n");
        return true;
    }
    return false;
}

// ------------------------------------------------------------------ textures
// The texture type without arrayness: a LOD query takes the same coordinates from a view and from its array.
static int tex_base_type(int t) {
    return t == TEXTYPE_2D_ARRAY ? TEXTYPE_2D : t == TEXTYPE_1D_ARRAY ? TEXTYPE_1D : t == TEXTYPE_CUBE_ARRAY ? TEXTYPE_CUBE : t;
}

static int tex_slot(Ctx *c, uint32_t index, int type, bool shadow, bool array) {
    if (index >= 8192 + 64) return 0;
    if (c->tex_slot[index]) {
        int s = c->tex_slot[index] - 1;
        if (type >= 0 && c->tex_lod_only[s] && tex_base_type(c->info->tex[s].type) == tex_base_type(type)) {
            c->info->tex[s].type = (uint8_t)type;  // (TMML so far: this lookup decides shadow and arrayness)
            c->info->tex[s].shadow = shadow;
            c->info->tex[s].is_array = array;
            c->tex_lod_only[s] = false;
            return s;
        }
        if (type >= 0 && c->tex_weak[s]) {
            ShaderTexture *t = &c->info->tex[s];
            t->type = (uint8_t)type;
            t->shadow = shadow;
            t->is_array = array;
            c->tex_weak[s] = false;
        } else if (c->glsl && type >= 0 && (c->info->tex[s].type != type || c->info->tex[s].shadow != shadow)) {
            fail(c, "texture %u used as two types", index);  // one GLSL sampler type per binding
        }
        return s;
    }
    bool weak = type < 0;
    if (weak) type = TEXTYPE_2D;
    int s = c->info->ntex++;
    if (s >= 31) { fail(c, "too many textures"); return 0; }
    c->tex_slot[index] = s + 1;
    c->tex_weak[s] = weak;
    ShaderTexture *t = &c->info->tex[s];
    t->handle_offset = index < 8192 ? index * 4 : 0;
    if (index >= 8192) {  // a bindless handle in a uniform buffer: the runtime reads it from there (bindless_slot)
        t->bindless = true;
        t->bindless_cbuf = c->btex[index - 8192].cb;
        t->bindless_offset = c->btex[index - 8192].off;
    }
    t->type = (uint8_t)type;
    t->shadow = shadow;
    t->is_array = array;
    return s;
}

// TMML: a LOD query reads the same from a shadow sampler as from a plain one, and from an array as from one layer
// (games query a 2D view of a texture they sample as a 2D array). A slot whose type is known keeps its shadow flag
// and arrayness; a new (or only guessed) one is plain and as encoded until a lookup decides.
static int tex_slot_lod(Ctx *c, uint32_t index, int type, bool array) {
    if (index >= 8192 + 64) return tex_slot(c, index, type, false, array);
    bool known = c->tex_slot[index] && !c->tex_weak[c->tex_slot[index] - 1];
    if (known && tex_base_type(c->info->tex[c->tex_slot[index] - 1].type) == tex_base_type(type)) return c->tex_slot[index] - 1;
    int s = tex_slot(c, index, type, false, array);
    if (!known && !c->fail) c->tex_lod_only[s] = true;
    return s;
}

// (GLSL) Slot s reads the stencil aspect of a depth / stencil texture (ShaderKey stencil mask, set by the runtime where
// the bound texture or its view is in NVN's stencil mode): a usampler, each texel read as the integer's bits - what the
// console's registers get from an integer texture. Never a shadow or pool slot (the runtime sets no such bit).
static bool glsl_stencil_slot(const Ctx *c, int s) {
    return c->glsl && s >= 0 && s < 16 && ((maxwell_key_stencil(c->key) >> s) & 1) && s < c->info->ntex && !c->info->tex[s].shadow &&
           !c->info->tex[s].pool && c->info->tex[s].type != TEXTYPE_BUFFER;
}

// ---- bindless textures (TEX.B, TXQ.B, TMML.B, TLD4.B, TLD.B): the handle register's source, as Ryujinx's
// BindlessElimination.TryConvertBindless (MIT) finds it, but on the instruction words: the last writer of the register
// before the instruction, over straight-line code only (no label in between: no other path can bring another value).
// A handle loaded from a constant buffer at a constant offset (MOV Rh, c[s][imm]; LDC Rh, c[s][RZ + imm], 32-bit) is
// usable: from c[2], NVN's texture handle buffer, it is the bound texture at that offset; from a uniform buffer the
// runtime reads it there at draw time (ShaderTexture.bindless). Anything else fails by name (bindless_slot).

// Whether the instruction can write register h, or may (multi-register results, the rest of the family included).
// Instructions with no register result say no; unsure says yes (the caller then gives up).
static bool bl_writes(uint64_t w, int h) {
    int d = (int)bits(w, 0, 8);
    uint64_t t12 = w & 0xfff0000000000000ull, t13 = w & 0xfff8000000000000ull;
    if (t13 == 0x50b0000000000000ull) return false;                                                  // NOP
    if (t13 == 0xeed8000000000000ull || t13 == 0xef50000000000000ull || t13 == 0xef58000000000000ull) return false;  // STG STL STS
    if (t13 == 0xebf8000000000000ull) return false;                                                  // RED
    if ((w & 0xffe0000000000000ull) == 0xeb20000000000000ull) return false;                         // SUST.B SUST SUST.D.B SUST.D
    if ((w >> 61) == 5) return false;                                                                // ST
    if (t12 == 0x5b60000000000000ull || t12 == 0x4b60000000000000ull || (w & 0xfef0000000000000ull) == 0x3660000000000000ull) return false;  // ISETP
    if (t12 == 0x5bb0000000000000ull || t12 == 0x4bb0000000000000ull || (w & 0xfef0000000000000ull) == 0x36b0000000000000ull) return false;  // FSETP
    if (t12 == 0x5b80000000000000ull || t12 == 0x4b80000000000000ull || (w & 0xfef0000000000000ull) == 0x3680000000000000ull) return false;  // DSETP
    if (t13 == 0x5090000000000000ull || t13 == 0x50a0000000000000ull) return false;                  // PSETP CSETP
    if (t12 == 0xe240000000000000ull || t12 == 0xe300000000000000ull || t12 == 0xe290000000000000ull || t12 == 0xe2a0000000000000ull ||
        t12 == 0xe2b0000000000000ull || t13 == 0xf0f8000000000000ull || t12 == 0xe340000000000000ull || t12 == 0xe350000000000000ull)
        return false;                                                                                // BRA EXIT SSY PBK PCNT SYNC BRK CONT
    if (t13 == 0xf0a8000000000000ull || t13 == 0xef98000000000000ull || t13 == 0xf0f0000000000000ull) return false;  // BAR MEMBAR DEPBAR
    if (d == 255) d = -16;  // RZ: no result in the first register
    // IPA and MUFU: one 32-bit result, Rd alone. Fragment shaders load their inputs and take 1/w between a handle's
    // MOV from c[2] and its TMML.B (one game: 6 programs). Seen as "unsure" (IPA) or as two registers
    // (MUFU), the handle register looked overwritten: the program failed and its draws were skipped every frame.
    if ((w & 0xff00000000000000ull) == 0xe000000000000000ull || t13 == 0x5080000000000000ull) return h == d;  // IPA, MUFU
    uint64_t top = w >> 56;
    if (t13 == 0xdf58000000000000ull || t13 == 0xdf60000000000000ull)  // TMML, TMML.B: one register per mask component
        return h >= d && h < d + __builtin_popcountll(bits(w, 31, 4));
    if (top >= 0xc0 && top <= 0xdf) {  // textures: up to 4 results, the S forms a second pair at gpr28
        int d1 = (int)bits(w, 28, 8);
        // TEXS TLDS (0xd8-0xdb) and TLD4S (0xdf0, 0xdf1): two pairs, Rd, Rd + 1 and Rd2, Rd2 + 1 (Ryujinx InstTexs /
        // InstTlds / InstTld4s, MIT: Dest and Dest2, two components each), not Rd .. Rd + 3. (One game's compute shader
        // loads its image handle into R31, then a TLDS into R28, R29: read as four wide, the handle looked computed.)
        bool s2 = (top >= 0xd8 && top <= 0xdb) || (w & 0xffe0000000000000ull) == 0xdf00000000000000ull;
        return (h >= d && h <= d + (s2 ? 1 : 3)) || ((top >= 0xd0) && d1 != 255 && h >= d1 && h <= d1 + 1);
    }
    if ((w >> 61) == 4 || t13 == 0xeed0000000000000ull || t13 == 0xef40000000000000ull || t13 == 0xef48000000000000ull ||
        t13 == 0xef90000000000000ull || t13 == 0xefd8000000000000ull || t12 == 0xed00000000000000ull || t12 == 0xec00000000000000ull)
        return h >= d && h <= d + 3;   // LD LDG LDL LDS LDC ALD ATOM ATOMS: up to 128 bits
    // S2R: Rd alone (Ryujinx InstS2r, MIT: one Dest). Compute shaders read their thread / block ids between a handle's
    // MOV from c[2] and its SUST.B (one game: the handle looked overwritten by every S2R after it).
    if (t13 == 0xf0c8000000000000ull) return h == d;
    if ((w >> 60) == 0xe || (w >> 60) == 0xf) return true;  // other control / memory words: not known here
    {   // ALU: Rd alone, but for the ops with a 64-bit result in Rd, Rd + 1 - DADD DMUL DFMA DMNMX (.F64) and the
        // conversions F2F (.F64), F2I (.S64 / .U64), I2F (.F64), all of their forms taken as wide (Ryujinx writes
        // Rd + 1 only there: InstEmitHelper SetDest isFP64, InstEmitConversion; IADD3 XMAD SHF LEA IMAD P2R VOTE
        // write Rd only, R2P / the SETPs no register). (Taking every ALU op as two wide counted MOV R8, c[..] as the
        // writer of a handle in R9.)
        uint64_t t5 = w & 0xfff8000000000000ull, ti = w & 0xfef8000000000000ull, tf = w & 0xff78000000000000ull;
        bool wide = t5 == 0x5c70000000000000ull || t5 == 0x4c70000000000000ull || ti == 0x3870000000000000ull ||  // DADD
                    t5 == 0x5c80000000000000ull || t5 == 0x4c80000000000000ull || ti == 0x3880000000000000ull ||  // DMUL
                    tf == 0x5b70000000000000ull || tf == 0x4b70000000000000ull || ti == 0x3670000000000000ull ||  // DFMA
                    t5 == 0x5370000000000000ull ||
                    t5 == 0x5c50000000000000ull || t5 == 0x4c50000000000000ull || ti == 0x3850000000000000ull ||  // DMNMX
                    t5 == 0x5ca8000000000000ull || t5 == 0x4ca8000000000000ull || ti == 0x38a8000000000000ull ||  // F2F
                    t5 == 0x5cb0000000000000ull || t5 == 0x4cb0000000000000ull || ti == 0x38b0000000000000ull ||  // F2I
                    t5 == 0x5cb8000000000000ull || t5 == 0x4cb8000000000000ull || ti == 0x38b8000000000000ull;   // I2F
        return wide ? h >= d && h <= d + 1 : h == d;
    }
}

// (fragment) Whether word w may write register h, for fs_depth_fragz: bl_writes, but the flow-control words (0xe2x,
// 0xe3x: BRA BRX JMP JMX CAL JCAL RET PRET EXIT PEXIT KIL SSY PBK PCNT BRK CONT LONGJMP PLONGJMP BPT ...) and SYNC
// write no register, and S2R writes Rd alone (bl_writes takes those as unsure). @!PT words never run.
static bool fsd_writes(uint64_t w, int h) {
    if (bits(w, 16, 3) == PT && bits(w, 19, 1)) return false;
    uint64_t top = w >> 56, t13 = w & 0xfff8000000000000ull;
    if (top == 0xe2 || top == 0xe3 || t13 == 0xf0f8000000000000ull) return false;
    if (t13 == 0xf0c8000000000000ull) return (int)bits(w, 0, 8) == h;  // S2R
    return bl_writes(w, h);
}
#define OPMW(w_, val, mask) (((w_) & (uint64_t)(mask)) == (uint64_t)(val))
// Word w as the writer of handle register h: 0 not one (the walk goes on), 1 a load of c[*cb][*off] at a constant
// offset, 2 another writer, 3 a call (*why says which), 4 a load as 1 under a predicate (why: a predicated writer)
static int bl_word(Ctx *c, uint64_t w, int h, int *cb, uint32_t *off, const char **why) {
    (void)c;
    int pr = (int)bits(w, 16, 3);
    bool prn = bits(w, 19, 1);
    if (pr == PT && prn) return 0;  // @!PT: never runs
    if ((w & 0xfff0000000000000ull) == 0xe260000000000000ull || (w & 0xfff0000000000000ull) == 0xe220000000000000ull) {
        *why = "a call between the handle and its use"; return 3;  // CAL / JCAL
    }
    // (pool lookups on: an IPA writes Rd alone - Ryujinx InstIpa, one Dest - so one into another register is no
    // writer. Off, bl_writes takes it as one as before: the classification without the switch is unchanged.)
    if (maxwell_pool_textures && OPMW(w, 0xe00000000000ff00ull, 0xff0000400000ff00ull) && (int)bits(w, 0, 8) != h) return 0;
    if (!bl_writes(w, h)) return 0;
    bool guard = !(pr == PT && !prn);
    if ((w & 0xfff8000000000000ull) == 0x4c98000000000000ull && (int)bits(w, 0, 8) == h) {  // MOV Rh, c[s][imm]
        *cb = (int)bits(w, 34, 5);
        *off = (uint32_t)bits(w, 20, 14) * 4;
        if (guard) *why = "a predicated writer";
        return guard ? 4 : 1;
    }
    if ((w & 0xfff8000000000000ull) == 0xef90000000000000ull && (int)bits(w, 0, 8) == h && bits(w, 8, 8) == RZ &&
        bits(w, 48, 3) == 4) {  // LDC Rh, c[s][RZ + imm] (32-bit)
        *cb = (int)bits(w, 36, 5);
        *off = (uint32_t)bits(w, 20, 16);
        if (guard) *why = "a predicated writer";
        return guard ? 4 : 1;
    }
    // (a handle from an attribute, IPA: the vertex shader's value, flat; not known here)
    *why = guard ? "a predicated writer" : (w & 0xff00000000000000ull) == 0xe000000000000000ull ? "an attribute (IPA)" : "a computed handle";
    return 2;
}

#define BL_LABEL_WHY "a label between the handle and its use"
// pool_slot's writer key for a label-between handle (L1b): no single writer word. Every such lookup of a register
// shares one slot per type, and each captures the register's value again just before it (ph<s>)
#define BL_POOL_LABEL_WJ (SIZE_MAX - 1)
// The source of handle register h of the instruction at c->xpc: true with c[*cb][*off]; false with why
static bool bindless_src(Ctx *c, int h, int *cb, uint32_t *off, const char **why, size_t *wj) {
    *why = "no writer before it";
    *wj = SIZE_MAX;
    if (h == RZ) { *why = "RZ"; return false; }
    if (!c->xcode) return false;
    size_t k = c->xpc / 8;
    for (int steps = 0; steps < 4096; steps++) {
        if (k >= c->xend || c->xlabel[k]) { *why = BL_LABEL_WHY; return false; }
        if (k == 0) return false;
        size_t j = k - 1;
        if (j % 4 == 0) { if (j == 0) return false; j--; }
        uint64_t w = c->xcode[j];
        k = j;
        int r = bl_word(c, w, h, cb, off, why);
        if (r == 0) continue;
        if (r != 3) *wj = j;
        return r == 1;
    }
    return false;
}

// ---- handle arms (GLSL). A handle that reaches its lookup over a label - a branch target, or where a SYNC / BRK /
// CONT lands - is traced back along every path into the label, as Ryujinx's BindlessElimination follows a handle
// through the phi nodes of its SSA form (MIT; here on the instruction words, with the flow predecessors below).
// Every path must end at a load from a constant buffer at a constant offset (bl_word 1); one source on all of them
// is a plain bound or uniform-buffer handle again. Several (a texture handle table: one game's
// pixel shaders take one of c[2]'s handles on each branch arm) make a select: the lookup once per source,
// each with its own bound slot, chosen by which load ran (hsel<h>), no descriptor indexing. Any other writer on a
// path, a path from the entry with no writer, or flow it can't follow (indirect jumps, calls, stacks
// static_stacks_resolve can't resolve) fails by name, as before ("a label between ...", the arm's reason added).
static bool static_stacks_resolve(const uint64_t *code, size_t end, const uint8_t *label, uint32_t *pop_target,
                                  const BrxTab *brx, int nbrx);
static bool flow_never(uint64_t w);
static bool bl_pop_word(uint64_t w) {  // SYNC BRK CONT
    uint64_t t12 = w & 0xfff0000000000000ull;
    return (w & 0xfff8000000000000ull) == 0xf0f8000000000000ull || t12 == 0xe340000000000000ull || t12 == 0xe350000000000000ull;
}
// Whether execution can go on from word w to the next one
static bool bl_falls(uint64_t w) {
    int pr = (int)bits(w, 16, 3);
    bool prn = bits(w, 19, 1);
    if (pr == PT && prn) return true;
    uint64_t t12 = w & 0xfff0000000000000ull;
    bool always = pr == PT && !prn;
    if (t12 == 0xe240000000000000ull || t12 == 0xe300000000000000ull)  // BRA EXIT: unconditional when the flag test is T
        return !(always && (w & 0x1f) == 15);
    if (bl_pop_word(w) || t12 == 0xe320000000000000ull || t12 == 0xe210000000000000ull || t12 == 0xe200000000000000ull ||
        t12 == 0xe250000000000000ull || t12 == 0xe310000000000000ull)  // RET JMP JMX BRX LONGJMP
        return !always;
    return true;
}
static bool bl_flow_build(Ctx *c) {
    if (c->bl_flow) return c->bl_flow > 0;
    c->bl_flow = -1;
    const uint64_t *code = c->xcode;
    size_t end = c->xend;
    if (c->nbrx) return false;
    bool pops = false;
    for (size_t i = 1; i < end; i++) {
        if (i % 4 == 0) continue;
        uint64_t w = code[i], t12 = w & 0xfff0000000000000ull;
        if (bits(w, 16, 3) == PT && bits(w, 19, 1)) continue;
        if (t12 == 0xe250000000000000ull || t12 == 0xe210000000000000ull || t12 == 0xe200000000000000ull || t12 == 0xe260000000000000ull ||
            t12 == 0xe220000000000000ull || t12 == 0xe320000000000000ull || t12 == 0xe270000000000000ull || t12 == 0xe310000000000000ull ||
            t12 == 0xe280000000000000ull || (t12 == 0xe240000000000000ull && (w & 0x20)))
            return false;  // BRX JMP JMX CAL JCAL RET PRET LONGJMP PLONGJMP, BRA through a constant buffer
        pops |= bl_pop_word(w);
    }
    const uint32_t *pop = c->pop_target;
    if (pops && !pop) {
        c->bl_pop = calloc(end + 1, sizeof *c->bl_pop);
        if (!static_stacks_resolve(code, end, c->xlabel, c->bl_pop, NULL, 0)) return false;
        pop = c->bl_pop;
    }
    c->bl_pidx = calloc(end + 2, sizeof *c->bl_pidx);
    for (int pass = 0; pass < 2; pass++) {  // count, then fill
        if (pass) {
            for (size_t k = 0; k <= end; k++) c->bl_pidx[k + 1] += c->bl_pidx[k];
            c->bl_pred = malloc((c->bl_pidx[end + 1] + 1) * sizeof *c->bl_pred);
        }
        uint32_t *fill = pass ? calloc(end + 1, sizeof *fill) : NULL;
        for (size_t i = 1; i < end; i++) {
            if (i % 4 == 0) continue;
            uint64_t w = code[i];
            if ((bits(w, 16, 3) == PT && bits(w, 19, 1)) || flow_never(w)) continue;
            int64_t t = -1;
            if ((w & 0xfff0000000000020ull) == 0xe240000000000000ull) t = norm_target((int64_t)(i * 8) + 8 + sbits(w, 20, 24)) / 8;
            else if (bl_pop_word(w) && pop[i]) t = pop[i] / 8;
            if (t < 0 || (size_t)t >= end) continue;
            if (!pass) c->bl_pidx[t + 1]++;
            else c->bl_pred[c->bl_pidx[t] + fill[t]++] = (uint32_t)i;
        }
        free(fill);
    }
    c->bl_flow = 1;
    return true;
}
// Whether word w may write predicate q (then a predicated load's pair is no longer known to cover every case). The
// predicate writers, from Ryujinx's InstTable (MIT): the SETPs (results at bits 3-5 and 0-2), and R2P VOTE SHFL LOP
// LOP3 LOP32I LEA FCHK, taken as writing any
static bool bl_writes_pred(uint64_t w, int q) {
    if (bits(w, 16, 3) == PT && bits(w, 19, 1)) return false;
    uint64_t t13 = w & 0xfff8000000000000ull, t12 = w & 0xfff0000000000000ull, tf = w & 0xfef8000000000000ull, tg = w & 0xfef0000000000000ull;
    bool setp = t12 == 0x5b60000000000000ull || t12 == 0x4b60000000000000ull || tg == 0x3660000000000000ull ||  // ISETP
                t12 == 0x5bb0000000000000ull || t12 == 0x4bb0000000000000ull || tg == 0x36b0000000000000ull ||  // FSETP
                t12 == 0x5b80000000000000ull || t12 == 0x4b80000000000000ull || tg == 0x3680000000000000ull ||  // DSETP
                t13 == 0x5d20000000000000ull || (w & 0xfe80000000000000ull) == 0x7e00000000000000ull ||
                (w & 0xfe80000000000000ull) == 0x7e80000000000000ull ||                                        // HSETP2
                t13 == 0x5090000000000000ull || t13 == 0x50a0000000000000ull || t13 == 0x50f0000000000000ull;   // PSETP CSETP VSETP
    if (setp) return (int)bits(w, 3, 3) == q || (int)bits(w, 0, 3) == q;
    return t13 == 0x5cf0000000000000ull || t13 == 0x4cf0000000000000ull || tf == 0x38f0000000000000ull ||  // R2P
           t13 == 0x50d8000000000000ull || t13 == 0xef10000000000000ull ||                                  // VOTE SHFL
           t13 == 0x5c40000000000000ull || t13 == 0x4c40000000000000ull || tf == 0x3840000000000000ull ||  // LOP
           t13 == 0x5be0000000000000ull || (w & 0xfe00000000000000ull) == 0x0200000000000000ull ||
           (w & 0xfc00000000000000ull) == 0x3c00000000000000ull || (w & 0xfc00000000000000ull) == 0x0400000000000000ull ||  // LOP3 LOP32I
           t13 == 0x5bd0000000000000ull || t13 == 0x4bd0000000000000ull || tf == 0x36d0000000000000ull ||  // LEA
           t13 == 0x5c88000000000000ull || t13 == 0x4c88000000000000ull || tf == 0x3888000000000000ull;    // FCHK
}
// (fragment) Word w is IPA Rd = a[0x78] (position z: gl_FragCoord.z, attr_load), non-indexed, pass or sc mode (not
// multiply, not constant), no saturate
static bool fsd_ipa_z(uint64_t w, int d) {
    return (w & 0xff0000400000ff00ull) == 0xe00000000000ff00ull && (int)bits(w, 0, 8) == d && bits(w, 28, 10) == 0x78 &&
           (bits(w, 54, 2) == 0 || bits(w, 54, 2) == 3) && !bits(w, 51, 1);  // (attr_load: no multiply for position)
}
// (fs_depth_fragz) a set of walk states, open addressing; true when key was new
typedef struct { uint64_t *k; size_t cap, n; } FsdSet;
static bool fsd_add(FsdSet *t, uint64_t key) {
    key++;
    if (2 * (t->n + 1) > t->cap) {
        FsdSet o = *t;
        t->cap = t->cap ? t->cap * 2 : 1024; t->n = 0; t->k = calloc(t->cap, sizeof *t->k);
        for (size_t i = 0; i < o.cap; i++) if (o.k[i]) fsd_add(t, o.k[i] - 1);
        free(o.k);
    }
    size_t i = (size_t)(key * 0x9E3779B97F4A7C15ull >> 20) & (t->cap - 1);
    while (t->k[i]) { if (t->k[i] == key) return false; i = (i + 1) & (t->cap - 1); }
    t->k[i] = key; t->n++;
    return true;
}
typedef struct { size_t k; uint16_t reg; uint8_t bad; } FsdPos;
// The fragment shader's depth output (register dreg at EXIT): 1 when on every path into every EXIT the value the
// translator writes as gl_FragDepth is gl_FragCoord.z, as a backward walk over the paths finds it (bindless_arms' walk,
// the same predecessor lists): the last word that may write the register is fsd_ipa_z into it (unpredicated; under a
// predicate the older value stays possible and the walk goes on), or a plain MOV from another register (the walk then
// follows that one). Any other writer leaves the path "bad": it is still fine when every path into that writer passes an
// unconditional KIL first (the fragment is dropped, nothing is written: One game's shaders zero the depth
// register after a discard). A path with no writer at all gives the register's undefined initial value (the console's
// too; GLSL: gl_FragDepth not written on a path is undefined), so any value is right there. Then the output can be left
// out: the fixed-function depth is the same interpolated depth (Vulkan: FragCoord z). 0 otherwise, with *other the
// first writer that decided it (or 1: flow the walk can't follow, bl_flow_build; 2: too long). One game's G-buffer
// shaders use the depth register as a temporary, then move gl_FragCoord.z into it before EXIT (11-19 census: fs
// f9fc6d33, c4eb51cd ...): the gl_FragDepth kept early depth tests and HiZ off for half the scene's draws (UHD 630
// ANV: 4.3 ms of 22.9).
static int fs_depth_fragz(Ctx *c, int dreg, uint64_t *other) {
    *other = 0;
    if (dreg >= RZ) return 0;
    if (!bl_flow_build(c)) { *other = 1; return 0; }
    static int nodiscard = -1;
    if (nodiscard < 0) nodiscard = gfxhost__env_on("NXGLUE_DEBUG_TEST:no_discard", 0);  // (KIL is translated as nothing)
    const uint64_t *code = c->xcode;
    size_t end = c->xend;
    FsdSet seen = {0};
    size_t sn = 0, scap = 64;
    FsdPos *stack = malloc(scap * sizeof *stack);
    long budget = 1L << 22;
    bool ok = true;
    int exits = 0;
    for (size_t i = 1; i < end && ok; i++) {
        uint64_t w = code[i];
        if (i % 4 == 0 || (w & 0xfff0000000000000ull) != 0xe300000000000000ull || (bits(w, 16, 3) == PT && bits(w, 19, 1))) continue;
        exits++;
        sn = 0;
        stack[sn++] = (FsdPos){i, (uint16_t)dreg, 0};
        while (sn && ok) {
            FsdPos at = stack[--sn];
            size_t k = at.k;
            int reg = at.reg, bad = at.bad;
            uint64_t why = 0;
            for (;;) {
                if (--budget < 0) { *other = 2; ok = false; break; }
                if (c->xlabel[k]) {  // the paths into k: its branches and pops, then the word before it
                    if (!fsd_add(&seen, (uint64_t)k << 9 | (uint64_t)reg << 1 | (uint64_t)bad)) break;
                    for (uint32_t q = c->bl_pidx[k]; q < c->bl_pidx[k + 1]; q++) {
                        if (sn == scap) stack = realloc(stack, (scap *= 2) * sizeof *stack);
                        stack[sn++] = (FsdPos){c->bl_pred[q], (uint16_t)reg, (uint8_t)bad};
                    }
                }
                if (k <= 1) {  // the start: no writer on this path (undefined) - or a bad writer no KIL is before
                    if (bad) { *other = why ? why : 3; ok = false; }
                    break;
                }
                size_t j = k - 1;
                if (j % 4 == 0) { if (j == 0) { if (bad) { *other = why ? why : 3; ok = false; } break; } j--; }
                uint64_t wj = code[j];
                if (!bl_falls(wj)) break;  // nothing falls into k from j: only its branches
                k = j;
                bool always = bits(wj, 16, 3) == PT && !bits(wj, 19, 1);
                if (bad) {
                    if (!nodiscard && always && (wj & 0xfff0000000000000ull) == 0xe330000000000000ull && (wj & 0x1f) == 15) break;  // KIL
                    continue;
                }
                if (!fsd_writes(wj, reg)) continue;
                if (fsd_ipa_z(wj, reg)) { if (always) break; continue; }  // this path's value / an older one stays possible
                if (always && (wj & 0xfff8000000000000ull) == 0x5c98000000000000ull && (int)bits(wj, 0, 8) == reg && bits(wj, 20, 8) != RZ) {
                    reg = (int)bits(wj, 20, 8);  // MOV reg, Rb: the value is Rb's here
                    continue;
                }
                bad = 1;
                why = wj;
                if (!*other) *other = wj;
            }
        }
    }
    free(seen.k); free(stack);
    return ok && exits ? 1 : 0;
}
typedef struct { uint8_t cb; uint32_t off; } HArm;
// Every path into the lookup at c->xpc, back to the writer of handle register h: true with the sources (*narm, at
// most 16) and the loads (wr, *nwr, at most 64); false with why. A load under a predicate (@P MOV Rh, c[..]) is a
// source that leaves the other case open: the walk goes on past it, and ends at the load under the opposite
// predicate (the compiler's @P0 / @!P0 pair) if nothing between them may write that predicate (pend: 1 + 2 p + neg)
typedef struct { size_t k; uint8_t pend; } BlPos;
static bool bindless_arms(Ctx *c, int h, HArm *arm, int *narm, HselW *wr, int *nwr, const char **why) {
    *narm = *nwr = 0;
    if (!bl_flow_build(c)) { *why = "flow it can't follow: an indirect jump, a call or unresolved stacks"; return false; }
    size_t end = c->xend;
    uint16_t *seen = calloc(end + 1, sizeof *seen);  // (per label, the pend states its paths were taken with)
    int sn = 0, scap = 64;
    BlPos *stack = malloc((size_t)scap * sizeof *stack);
    stack[sn++] = (BlPos){c->xpc / 8, 0};
    long budget = 1L << 20;
    bool ok = true;
    while (sn && ok) {
        BlPos at = stack[--sn];
        size_t k = at.k;
        int pend = at.pend;
        for (;;) {
            if (--budget < 0) { *why = "a trace too long"; ok = false; break; }
            if (k >= end) { *why = "no writer before it"; ok = false; break; }
            if (c->xlabel[k]) {  // the paths into k: its branches and pops, then the word before it
                if (seen[k] & (1u << pend)) break;
                seen[k] |= (uint16_t)(1u << pend);
                for (uint32_t q = c->bl_pidx[k]; q < c->bl_pidx[k + 1]; q++) {
                    if (sn == scap) stack = realloc(stack, (size_t)(scap *= 2) * sizeof *stack);
                    stack[sn++] = (BlPos){c->bl_pred[q], (uint8_t)pend};
                }
            }
            if (k == 0) { *why = "no writer before it"; ok = false; break; }
            size_t j = k - 1;
            if (j % 4 == 0) { if (j == 0) { *why = "no writer before it"; ok = false; break; } j--; }
            uint64_t w = c->xcode[j];
            if (!bl_falls(w)) break;  // nothing falls into k from j: only its branches
            k = j;
            int cb = 0;
            uint32_t off = 0;
            int r = bl_word(c, w, h, &cb, &off, why);
            if (r == 0) {
                if (pend && bl_writes_pred(w, (pend - 1) >> 1)) pend = 0;
                continue;
            }
            if (r != 1 && r != 4) { ok = false; break; }
            int a = 0;
            while (a < *narm && !(arm[a].cb == cb && arm[a].off == off)) a++;
            if (a == *narm) {
                if (a == 16) { *why = "more than 16 handles on its paths"; ok = false; break; }
                arm[a].cb = (uint8_t)cb, arm[a].off = off, (*narm)++;
            }
            bool dup = false;
            for (int q = 0; q < *nwr && !dup; q++) dup = wr[q].j == j;
            if (!dup) {
                if (*nwr == 64) { *why = "more than 64 handle loads on its paths"; ok = false; break; }
                wr[(*nwr)++] = (HselW){(uint32_t)j, (uint32_t)cb << 16 | off, (uint8_t)h};
            }
            if (r == 1) break;  // this path's source
            int p = (int)bits(w, 16, 3), n = (int)bits(w, 19, 1);
            if (pend && (pend - 1) >> 1 == p && ((pend - 1) & 1) != n) break;  // the pair's other half: every case has a source
            if (!pend) pend = 1 + 2 * p + n;
        }
    }
    free(seen);
    free(stack);
    if (ok && !*narm) { *why = "no writer before it"; ok = false; }
    return ok;
}

// A pool lookup's slot (maxwell_pool_textures, GLSL): handle register h, last written by word wj. The slot has no
// binding: glsl_finish declares t<s> as the pool arrays indexed by ph<s>, the register's value captured here, before
// the lookup. One slot per (writer word, register, type, shadow): lookups with the same writer read the same value.
// A size query (type < 0) takes the slot of a lookup with the same writer, or a 2D one the next lookup settles.
static int pool_slot(Ctx *c, const char *what, size_t wj, int h, int type, bool shadow, bool array) {
    int s = -1;
    for (int i = 0; i < c->info->ntex && s < 0; i++) {
        ShaderTexture *t = &c->info->tex[i];
        if (!t->pool || c->pslot[i].wj != wj || c->pslot[i].h != h) continue;
        if (type < 0 || c->tex_weak[i] || (t->type == type && t->shadow == shadow)) s = i;
    }
    if (s >= 0 && type >= 0 && c->tex_weak[s]) {
        ShaderTexture *t = &c->info->tex[s];
        t->type = (uint8_t)type, t->shadow = shadow, t->is_array = array;
        c->tex_weak[s] = false;
    }
    if (s < 0) {
        s = c->info->ntex++;
        if (s >= 31) { fail(c, "too many textures"); return -1; }
        ShaderTexture *t = &c->info->tex[s];
        memset(t, 0, sizeof *t);
        t->pool = true;
        c->tex_weak[s] = type < 0;
        t->type = (uint8_t)(type < 0 ? TEXTYPE_2D : type);
        t->shadow = shadow, t->is_array = array;
        c->pslot[s].wj = wj, c->pslot[s].h = (uint8_t)h;
    }
    char rb[16];
    sp(&c->body, "    ph%d = %s;\n", s, reg(c, h, rb));
    (void)what;
    return s;
}

// NXGLUE_DEBUG_FEATURE=handle_arms=0: no trace over labels (bindless_arms), as before
static bool bl_arms_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:handle_arms"); on = !e || atoi(e) != 0; }
    return on != 0;
}

// The slot of a bindless lookup's texture (handle in register h), or -1 after failing by name ("bindless <what>: ...")
static int bindless_slot(Ctx *c, const char *what, int h, int type, bool shadow, bool array, bool lod_query) {
    int cb = 0;
    uint32_t off = 0;
    const char *why = NULL;
    size_t wj;
    bool arms_on = bl_arms_on();
    bool src = c->bl_force >= 0;
    if (src) {  // (emit_insn: the select's arm being emitted)
        cb = c->bl_sel[c->bl_force].cb, off = c->bl_sel[c->bl_force].off;
    } else if (!(src = bindless_src(c, h, &cb, &off, &why, &wj)) && arms_on && c->glsl && !strcmp(why, BL_LABEL_WHY)) {
        src = true;
        HArm arm[16];
        HselW wr[64];
        int narm, nwr;
        const char *aw = NULL;
        if (!bindless_arms(c, h, arm, &narm, wr, &nwr, &aw)) {
            // L1b: a path the arms cannot follow to a constant load (mostly a handle loaded from memory, LDG). With
            // the pool switch on, the register's value at the lookup indexes the pools (Tier C, pool_slot)
            if (!maxwell_pool_textures) { fail(c, "bindless %s: handle from " BL_LABEL_WHY " (a path: %s) (Tier C, pool lookups off)", what, aw); return -1; }
            int s = pool_slot(c, what, BL_POOL_LABEL_WJ, h, type, lod_query ? false : shadow, array);
            return c->fail ? -1 : s;
        }
        cb = arm[0].cb, off = arm[0].off;
        if (narm > 1) {  // a select: this lookup (arm 0) is emitted again once per arm (emit_insn)
            c->bl_nsel = narm, c->bl_sel_h = (uint8_t)h;
            for (int a = 0; a < narm; a++) c->bl_sel[a].cb = arm[a].cb, c->bl_sel[a].off = arm[a].off;
            HselPlan *pl = c->hplan;
            for (int i = 0; pl && !pl->ready && i < nwr; i++) {
                bool dup = false;
                for (int q = 0; q < pl->n && !dup; q++) dup = pl->w[q].j == wr[i].j && pl->w[q].h == wr[i].h;
                if (dup) continue;
                if (pl->n == pl->cap) pl->w = realloc(pl->w, (size_t)(pl->cap = pl->cap ? pl->cap * 2 : 16) * sizeof *pl->w);
                pl->w[pl->n++] = wr[i];
            }
        }
    }
    if (!src && maxwell_pool_textures && c->glsl && !strcmp(why, BL_LABEL_WHY)) {  // (L1b with the arms off: as above)
        int s = pool_slot(c, what, BL_POOL_LABEL_WJ, h, type, lod_query ? false : shadow, array);
        return c->fail ? -1 : s;
    }
    if (!src) {
        bool tierc = wj != SIZE_MAX && (!strcmp(why, "a computed handle") || !strcmp(why, "an attribute (IPA)") || !strcmp(why, "a predicated writer"));
        // (a Tier C program with the switch off says so: exec.c tierc_hint names the port setting once per run, and the
        // run logs and censuses count these failures apart from the rest)
        if (tierc && !maxwell_pool_textures) { fail(c, "bindless %s: handle from %s (Tier C, pool lookups off)", what, why); return -1; }
        if (!tierc || !c->glsl) { fail(c, "bindless %s: handle from %s", what, why); return -1; }
        if (!strcmp(why, "an attribute (IPA)")) {
            // the bits as the vertex shader wrote them: an IPA .CONSTANT (flat) of a generic attribute, no saturate, which
            // the fragment shader declares flat uvec4 (glsl_finish; a location also read interpolated fails there)
            // (bl_writes takes any 0xe0 word as a possible writer: an IPA into another register is not the handle's
            // source, and the lookup just reads the register - no attribute to check)
            uint64_t iw = c->xcode[wj];
            uint32_t addr = (uint32_t)bits(iw, 28, 10);
            bool ipa = OPMW(iw, 0xe00000000000ff00ull, 0xff0000400000ff00ull) || OPMW(iw, 0xe000004000000000ull, 0xff00004000000000ull);
            if (!ipa || (int)bits(iw, 0, 8) == h) {
                if (!ipa || c->stage != STAGE_FRAGMENT || bits(iw, 38, 1) || addr < 0x80 || addr >= 0x280 || bits(iw, 54, 2) != 2 || bits(iw, 51, 1)) {
                    fail(c, "bindless %s: handle from a non-flat attribute", what);
                    return -1;
                }
                c->handle_in_mask |= 1u << ((addr - 0x80) >> 4);
            }
        }
        int s = pool_slot(c, what, wj, h, type, lod_query ? false : shadow, array);  // (TMML: as tex_slot_lod makes a new slot)
        return c->fail ? -1 : s;
    }
    if (off & 3) { fail(c, "bindless %s: unaligned handle offset %#x", what, off); return -1; }
    uint32_t index;
    if (cb == 2) {
        index = off / 4;  // NVN's texture handle buffer: the bound texture at that offset
        if (index >= 8192) { fail(c, "bindless %s: handle offset %#x", what, off); return -1; }
    } else {
        int k = 0;
        while (k < c->nbtex && !(c->btex[k].cb == cb && c->btex[k].off == off)) k++;
        if (k == c->nbtex) {
            if (k == 64) { fail(c, "bindless %s: too many handles", what); return -1; }
            c->btex[k].cb = (uint8_t)cb;
            c->btex[k].off = off;
            c->nbtex++;
        }
        index = 8192 + (uint32_t)k;
    }
    int s = lod_query ? tex_slot_lod(c, index, type, array) : tex_slot(c, index, type, shadow, array);
    return c->fail ? -1 : s;
}

static const char *tex_type_name(int t) {
    switch (t) {
    case TEXTYPE_1D: return "1d";
    case TEXTYPE_3D: return "3d";
    case TEXTYPE_CUBE: return "cube";
    case TEXTYPE_2D_ARRAY: return "2d_array";
    case TEXTYPE_CUBE_ARRAY: return "cube_array";
    case TEXTYPE_1D_ARRAY: return "1d_array";
    default: return "2d";
    }
}

// Write texture results: component mask selects which of r,g,b,a go to consecutive registers.
static void write_tex_result(Ctx *c, int slot, const char *call, uint32_t mask, int d0, int d1, bool texs, bool f16) {
    // (a stencil slot: the usampler's uvec4 as bits; a gather is converted where it is made, glsl_gather)
    bool bits_of = glsl_stencil_slot(c, slot) && (!strncmp(call, "texture", 7) || !strncmp(call, "texelFetch", 10));
    sp(&c->body, bits_of ? "    { float4 t = uintBitsToFloat(%s);\n" : "    { float4 t = %s;\n", call);
    if (f16) {
        // TEXS/TLDS .F16: components (in mask order) packed as half pairs into d0 (lo, hi) and d1 (lo, hi)
        int comps[4], n = 0;
        for (int comp = 0; comp < 4; comp++) if (mask & (1u << comp)) comps[n++] = comp;
        char v[4][16];
        for (int i = 0; i < 4; i++) { if (i < n) sprintf(v[i], "t[%d]", comps[i]); else strcpy(v[i], "0.0f"); }
        const char *pk = c->glsl ? "      r%d = packHalf2x16(vec2(%s, %s));\n" : "      r%d = as_type<uint>(half2(half(%s), half(%s)));\n";
        if (d0 != RZ) { c->reg_used[d0] = 1; sp(&c->body, pk, d0, v[0], v[1]); }
        if (d1 != RZ) { c->reg_used[d1] = 1; sp(&c->body, pk, d1, v[2], v[3]); }
        sp(&c->body, "    }\n");
        return;
    }
    int regs[4], n = 0;
    if (texs) {
        // TEXS: up to two components in d0/d0+1, two more in d1/d1+1
        int out[4] = {d0, d0 == RZ ? RZ : d0 + 1, d1, d1 == RZ ? RZ : d1 + 1};
        for (int i = 0; i < 4; i++) regs[i] = out[i];
    } else {
        for (int i = 0; i < 4; i++) regs[i] = d0 == RZ ? RZ : d0 + i;
    }
    for (int comp = 0; comp < 4; comp++) {
        if (!(mask & (1u << comp))) continue;
        int r = regs[n++];
        if (r != RZ) { c->reg_used[r] = 1; sp(&c->body, "      r%d = as_type<uint>(t[%d]);\n", r, comp); }
    }
    sp(&c->body, "    }\n");
}

// Integer texel coordinates in guest units -> the (possibly larger) allocation of texture slot `slot`.
static const char *RSC2(Ctx *c, int slot, const char *fmt, ...) {
    static char bufs[4][1024];
    static int bi;
    char *o = bufs[bi++ & 3];
    char inner[700];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(inner, sizeof inner, fmt, ap);
    va_end(ap);
    if (c->stage == STAGE_VERTEX) { snprintf(o, 1024, "%s", inner); return o; }
    c->uses_rscale = true;
    snprintf(o, 1024, "rsc(%s, rscale[%d])", inner, slot + 1);
    return o;
}

// TEXS / TLDS: texture_info selects target and coordinate layout
static const char *alayer(Ctx *c, const char *r, int slot, char *buf) {
    if (c->glsl) sprintf(buf, "min(%s, uint(tsize%d(0).z) - 1u)", r, slot);
    else sprintf(buf, "min(%s, t%d.get_array_size() - 1u)", r, slot);
    return buf;
}
#define ALAYER(r, slot) alayer(c, (r), (slot), alloca(96))

// 2D normalized coordinates: a scaled texture whose contents occupy its top-left part (Dynamic resolution) is sampled
// there (prelude uvs(); rscale[1 + slot].zw). Vertex shaders have no rscale table: their lookups stay as they are.
static const char *uv2(Ctx *c, int slot, const char *x, const char *y, char *buf) {
    if (c->stage == STAGE_VERTEX) { snprintf(buf, 700, "%s2(%s, %s)", c->glsl ? "vec" : "float", x, y); return buf; }
    c->uses_rscale = true;
    snprintf(buf, 700, "uvs(%s2(%s, %s), rscale[%d])", c->glsl ? "vec" : "float", x, y, slot + 1);
    return buf;
}
#define UV2(slot, x, y) uv2(c, (slot), (x), (y), alloca(700))

// (glsl_sample, glsl_gather) A lookup's coordinates, n of them (co), into xs (1600 bytes): a register offset `off`
// (ivec2, or NULL) moves them by offset / the size of level L; 2D coordinates outside the vertex stage go through
// uvs() (Dynamic resolution); cube lookups take no offset.
static void glsl_coord(Ctx *c, char *xs, int slot, int n, bool cube, const char *const *co, const char *off, const char *L) {
    const size_t cap = 1600;
    if (n == 1) {
        if (off) snprintf(xs, cap, "(%s + float((%s).x) / float(tsize%d(%s).x))", co[0], off, slot, L);
        else snprintf(xs, cap, "%s", co[0]);
    } else if (n == 2) {
        if (off) snprintf(xs, cap, "(vec2(%s, %s) + vec2(%s) / vec2(tsize%d(%s).xy))", co[0], co[1], off, slot, L);
        else snprintf(xs, cap, "vec2(%s, %s)", co[0], co[1]);
        if (c->stage != STAGE_VERTEX) { char w[1700]; snprintf(w, sizeof w, "uvs(%s, rscale[%d])", xs, slot + 1); strcpy(xs, w); c->uses_rscale = true; }
    } else {
        if (off && !cube) snprintf(xs, cap, "vec3(vec2(%s, %s) + vec2(%s) / vec2(tsize%d(%s).xy), %s)", co[0], co[1], off, slot, L, co[2]);
        else snprintf(xs, cap, "vec3(%s, %s, %s)", co[0], co[1], co[2]);  // cube lookups take no offset
    }
}

// (glsl_sample, glsl_gather) NaN float coordinates read as 0 (the hardwares behaviour, as Ryujinxs sampling): co[0..n)
// each through nvnz(), into nz (the new list; buf: n x 600 bytes). Not for integer fetches, LOD queries or depth references.
static const char *const *glsl_nan_zero(Ctx *c, const char *const *co, int n, char (*buf)[600], const char **nz) {
    for (int i = 0; i < n; i++) { snprintf(buf[i], 600, "nvnz(%s)", co[i]); nz[i] = buf[i]; }
    c->nan_zero_used = true;
    return nz;
}

// GLSL texture lookup on slot `slot` (its type is final here: a conflicting use fails in tex_slot).
// co: coordinate expressions (1 for 1D, 2 for 2D, 3 for 3D / cube), layer: uint expression or NULL, dref: depth
// reference or NULL, lod_kind 0 implicit / 1 level / 2 bias (lod), off: ivec2 texel offset or NULL.
// GLSL offsets must be constants, so register offsets move the coordinates by offset / size of the level
// (level 0 for implicit-LOD lookups). Non-fragment stages have no implicit LOD: level 0 (+ bias).
static void glsl_sample(Ctx *c, char *out, int slot, const char *const *co, const char *layer, const char *dref,
                        int lod_kind, const char *lod, const char *off) {
    if (c->fail) { strcpy(out, "vec4(0.0f)"); return; }  // e.g. a type conflict: tex[slot] is not this lookup's type
    const ShaderTexture *t = &c->info->tex[slot];
    int type = t->type;
    bool cube = type == TEXTYPE_CUBE || type == TEXTYPE_CUBE_ARRAY;
    int n = (type == TEXTYPE_1D || type == TEXTYPE_1D_ARRAY) ? 1 : (type == TEXTYPE_2D || type == TEXTYPE_2D_ARRAY) ? 2 : 3;
    if (c->stage != STAGE_FRAGMENT && lod_kind != 1) {
        if (lod_kind == 0) lod = "0.0f";
        lod_kind = 1;
    }
    if (t->shadow && type == TEXTYPE_3D) { fail(c, "3d shadow texture"); strcpy(out, "vec4(0.0f)"); return; }
    if (layer && type != TEXTYPE_1D_ARRAY && type != TEXTYPE_2D_ARRAY && type != TEXTYPE_CUBE_ARRAY) {
        fail(c, "array lookup on a 3d texture");  // TEX .3D with the array bit
        strcpy(out, "vec4(0.0f)");
        return;
    }
    char L[600], xs[1600], P[2000], nzb[3][600];
    const char *nz[3];
    if (lod_kind == 1) snprintf(L, sizeof L, "int(%s)", lod); else strcpy(L, "0");
    glsl_coord(c, xs, slot, n, cube, glsl_nan_zero(c, co, n, nzb, nz), off, L);
    const char *extra = NULL;  // separate compare argument (cube array shadow)
    if (!t->shadow) {
        if (layer) snprintf(P, sizeof P, "vec%d(%s, float(%s))", n + 1, xs, layer);
        else snprintf(P, sizeof P, "%s", xs);
    } else if (type == TEXTYPE_CUBE_ARRAY) {
        snprintf(P, sizeof P, "vec4(%s, float(%s))", xs, layer ? layer : "0u");
        extra = dref;
    } else if (type == TEXTYPE_1D) {
        snprintf(P, sizeof P, "vec3(%s, 0.0f, %s)", xs, dref);
    } else if (layer) {
        snprintf(P, sizeof P, "vec%d(%s, float(%s), %s)", n + 2, xs, layer, dref);
    } else {
        snprintf(P, sizeof P, "vec%d(%s, %s)", n + 1, xs, dref);
    }
    char e[2000], ex[300] = "";
    if (extra) snprintf(ex, sizeof ex, ", %s", extra);
    if (lod_kind == 0) snprintf(e, sizeof e, "texture(t%d, %s%s)", slot, P, ex);
    else if (lod_kind == 1) snprintf(e, sizeof e, "textureLod(t%d, %s%s, %s)", slot, P, ex, lod);
    else snprintf(e, sizeof e, "texture(t%d, %s%s, %s)", slot, P, ex, lod);
    if (t->shadow) sprintf(out, "vec4(%s)", e);
    else strcpy(out, e);
}

// TEXS / TLDS in GLSL (same slot allocation order and result layout as the MSL switch in emit_texs)
static bool glsl_texs(Ctx *c, uint64_t w, bool fetch, int *slot_out, char *call, const char *A, const char *A1,
                      const char *Bv, const char *B1) {
    uint32_t index = (uint32_t)bits(w, 36, 13);
    int info = (int)bits(w, 53, 4);
    int slot;
    const char *co[3];
    char fa[64], fa1[64], fb[64], fb1[64];
    sprintf(fa, "as_type<float>(%s)", A); sprintf(fa1, "as_type<float>(%s)", A1);
    sprintf(fb, "as_type<float>(%s)", Bv); sprintf(fb1, "as_type<float>(%s)", B1);
    if (!fetch) {
        switch (info) {
        case 0: slot = tex_slot(c, index, TEXTYPE_1D, false, false); co[0] = fa;
            glsl_sample(c, call, slot, co, NULL, NULL, 0, NULL, NULL); break;
        case 1: slot = tex_slot(c, index, TEXTYPE_2D, false, false); co[0] = fa; co[1] = fb;
            glsl_sample(c, call, slot, co, NULL, NULL, 0, NULL, NULL); break;
        case 2: slot = tex_slot(c, index, TEXTYPE_2D, false, false); co[0] = fa; co[1] = fb;
            glsl_sample(c, call, slot, co, NULL, NULL, 1, "0.0f", NULL); break;
        case 3: slot = tex_slot(c, index, TEXTYPE_2D, false, false); co[0] = fa; co[1] = fa1;
            glsl_sample(c, call, slot, co, NULL, NULL, 1, fb, NULL); break;
        case 4: slot = tex_slot(c, index, TEXTYPE_2D, true, false); co[0] = fa; co[1] = fa1;
            glsl_sample(c, call, slot, co, NULL, fb, 0, NULL, NULL); break;
        case 5: slot = tex_slot(c, index, TEXTYPE_2D, true, false); co[0] = fa; co[1] = fa1;
            glsl_sample(c, call, slot, co, NULL, fb1, 1, fb, NULL); break;
        case 6: slot = tex_slot(c, index, TEXTYPE_2D, true, false); co[0] = fa; co[1] = fa1;
            glsl_sample(c, call, slot, co, NULL, fb, 1, "0.0f", NULL); break;
        case 7: slot = tex_slot(c, index, TEXTYPE_2D_ARRAY, false, true); co[0] = fa1; co[1] = fb;
            glsl_sample(c, call, slot, co, ALAYER(A, slot), NULL, 0, NULL, NULL); break;
        case 8: slot = tex_slot(c, index, TEXTYPE_2D_ARRAY, false, true); co[0] = fa1; co[1] = fb;
            glsl_sample(c, call, slot, co, ALAYER(A, slot), NULL, 1, "0.0f", NULL); break;
        case 9: slot = tex_slot(c, index, TEXTYPE_2D_ARRAY, true, true); co[0] = fa1; co[1] = fb;
            glsl_sample(c, call, slot, co, A, fb1, 1, "0.0f", NULL); break;
        case 10: slot = tex_slot(c, index, TEXTYPE_3D, false, false); co[0] = fa; co[1] = fa1; co[2] = fb;
            glsl_sample(c, call, slot, co, NULL, NULL, 0, NULL, NULL); break;
        case 11: slot = tex_slot(c, index, TEXTYPE_3D, false, false); co[0] = fa; co[1] = fa1; co[2] = fb;
            glsl_sample(c, call, slot, co, NULL, NULL, 1, "0.0f", NULL); break;
        case 12: slot = tex_slot(c, index, TEXTYPE_CUBE, false, false); co[0] = fa; co[1] = fa1; co[2] = fb;
            glsl_sample(c, call, slot, co, NULL, NULL, 0, NULL, NULL); break;
        case 13: slot = tex_slot(c, index, TEXTYPE_CUBE, false, false); co[0] = fa; co[1] = fa1; co[2] = fb;
            glsl_sample(c, call, slot, co, NULL, NULL, 1, fb1, NULL); break;
        default: fail(c, "texs info %d", info); return false;
        }
    } else {
        switch (info) {
        case 0: slot = tex_slot(c, index, TEXTYPE_1D, false, false);
            sprintf(call, "texelFetch(t%d, int(%s), 0)", slot, A); break;
        case 1: slot = tex_slot(c, index, TEXTYPE_1D, false, false);
            sprintf(call, "texelFetch(t%d, int(%s), int(%s))", slot, A, Bv); break;
        case 2: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "texelFetch(t%d, ivec2(%s), 0)", slot, RSC2(c, slot, "uint2(%s, %s)", A, Bv)); break;
        case 4: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "texelFetch(t%d, ivec2(%s), 0)", slot, RSC2(c, slot, "uint2(int2(%s, %s) + int2(int(%s << 28) >> 28, int(%s << 24) >> 28))", A, A1, Bv, Bv)); break;
        case 5: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "texelFetch(t%d, ivec2(%s), int(%s))", slot, RSC2(c, slot, "uint2(%s, %s)", A, A1), Bv); break;
        case 6:  // 2D multisample, level 0: x Ra, y Ra+1, the sample Rb (Ryujinx TldsTarget.Texture2DLodZeroMultisample)
            slot = tex_slot(c, index, TEXTYPE_2D_MS, false, false);
            sprintf(call, "texelFetch(t%d, ivec2(%s), int(%s))", slot, RSC2(c, slot, "uint2(%s, %s)", A, A1), Bv); break;
        case 7: slot = tex_slot(c, index, TEXTYPE_3D, false, false);
            sprintf(call, "texelFetch(t%d, ivec3(%s, %s, %s), 0)", slot, A, A1, Bv); break;
        case 8: slot = tex_slot(c, index, TEXTYPE_2D_ARRAY, false, true);
            sprintf(call, "texelFetch(t%d, ivec3(ivec2(%s), int(%s)), 0)", slot, RSC2(c, slot, "uint2(%s, %s)", A1, Bv), A); break;
        case 12: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "texelFetch(t%d, ivec2(%s), int(%s))", slot, RSC2(c, slot, "uint2(int2(%s, %s) + int2(int(%s << 28) >> 28, int(%s << 24) >> 28))", A, A1, B1, B1), Bv); break;
        default: fail(c, "tlds info %d", info); return false;
        }
    }
    *slot_out = slot;
    return true;
}

// TEXS / TLDS: the components written, from the write mask selector (bits 50-52) and whether Dest2 is RZ
static uint32_t texs_mask(uint64_t w) {
    static const uint32_t m2[] = {1, 2, 4, 8, 3, 9, 10, 12}, m4[] = {7, 11, 13, 14, 15, 15, 15, 15};
    return bits(w, 28, 8) == RZ ? m2[bits(w, 50, 3)] : m4[bits(w, 50, 3)];
}

// RED / ATOM: atomics on global memory, as Ryujinx's Red / Atom (MIT, InstEmitMemory.cs, EmitAtomicOp; fields from
// InstDecoders.cs InstRed / InstAtom). The address is STG's (Ra, with .E Ra + 1 too, plus Imm20) and goes the same
// way: compute (and the copies, maxwell_gmem_mirror) through the fast-copy table gfast_ first, else the heap (GMA_*:
// gatom_prelude, for the one buffer, the windows and the lazy chunks). RED drops the old value, ATOM writes it to Rd.
//  - ADD, MIN, MAX, AND, OR, XOR, EXCH (ATOM only: RED's op has 3 bits) on 32 bits; .S32 MIN / MAX compare as int,
//    in a compare-and-swap loop. INC / DEC / SAFEADD, 64 bits and the float sizes fail by name, as does an offset
//    with its top bit set (Ryujinx's RED takes Imm20 unsigned, its ATOM signed; the corpora have neither).
//  - GLSL only. A graphics stage with the copies fails by name: its ranges are per-submission copies, never written
//    back, so the result would be lost. So does a vertex-pipeline stage where the device has no vertex stores
//    (maxwell_vertex_stores: vertexPipelineStoresAndAtomics, which no Mali driver has).
enum { GA_ADD, GA_MIN, GA_MAX, GA_AND = 5, GA_OR, GA_XOR, GA_XCHG, GA_IMIN, GA_IMAX, GA_CAS, GA_N };
static const char *const ga_fn[GA_N] = {"atomicAdd", "atomicMin", "atomicMax", NULL, NULL, "atomicAnd", "atomicOr", "atomicXor",
                                        "atomicExchange", NULL, NULL, "atomicCompSwap"};
static const char *const ga_nm[GA_N] = {"ADD", "MIN", "MAX", NULL, NULL, "AND", "OR", "XOR", "XCHG", "IMIN", "IMAX", "CAS"};
static void emit_gatomic(Ctx *c, uint64_t w) {
    bool red = (w & 0xfff8000000000000ull) == 0xebf8000000000000ull;
    const char *nm = red ? "red" : "atom";
    int a = (int)bits(w, 8, 8), b = (int)(red ? bits(w, 0, 8) : bits(w, 20, 8)), d = red ? RZ : (int)bits(w, 0, 8);
    int op = (int)(red ? bits(w, 23, 3) : bits(w, 52, 4)), sz = (int)(red ? bits(w, 20, 3) : bits(w, 49, 3));
    bool wide = bits(w, 48, 1);
    if (sz > 1) { fail(c, "%s size %d", nm, sz); return; }
    if (op > GA_XCHG || !ga_fn[op]) { fail(c, "%s op %d", nm, op); return; }
    if (bits(w, 47, 1)) { fail(c, "%s: offset with its top bit set", nm); return; }
    if (!c->glsl) { fail(c, "%s: GLSL only", nm); return; }
    if (maxwell_gmem_mirror && c->stage != STAGE_COMPUTE) { fail(c, "%s: graphics stage with gmem copies", nm); return; }
    if (c->stage != STAGE_FRAGMENT && c->stage != STAGE_COMPUTE && !maxwell_vertex_stores) {
        fail(c, "%s in a vertex-pipeline shader: no vertex stores on this device", nm);
        return;
    }
    int k = sz == 1 && op == GA_MIN ? GA_IMIN : sz == 1 && op == GA_MAX ? GA_IMAX : op;
    uint32_t off = (uint32_t)bits(w, 28, 20);
    c->info->uses_gmem = true;
    c->uses_gmem_store = true;
    c->info->uses_gmem_store = true;  // (as a store: the non-coherent heap's write-back / invalidate, vertex cache pages)
    char addr[256], rb[16];
    if (a == RZ) sprintf(addr, "ulong(%u)", off);
    else if (wide) sprintf(addr, "((ulong(%s) << 32 | ulong(%s)) + ulong(%u))", R(a + 1), R(a), off);
    else sprintf(addr, "(ulong(%s) + ulong(%u))", R(a), off);
    sp(&c->body, "    { ulong ga = %s - 0x%llxul; bool ok = ga < 0x%llxul; uint gv = %s, go = 0u;\n", addr,
       (unsigned long long)maxwell_gmem_base, (unsigned long long)maxwell_gmem_size, reg(c, b, rb));
    bool heap = !maxwell_gmem_mirror;  // (the copies: outside the table there is no heap - the update is dropped)
    if (heap) c->gatom_ops |= (uint16_t)(1u << k | (k >= GA_IMIN ? 1u << GA_CAS : 0));
    char hp[96] = "";
    if (heap) snprintf(hp, sizeof hp, " else if (ok) go = GMA_%s(uint(ga >> 2), gv);", ga_nm[k]);
    if (c->stage == STAGE_COMPUTE) {
        c->info->uses_gmem_map = true;
        if (maxwell_gmem_mirror) sp(&c->body, "      uint fw = gfind(ga);\n");  // (copies: 64-bit lookup, ranges outside the heap too)
        else sp(&c->body, "      uint fw = ok ? gfindw(uint(ga)) : 0xFFFFFFFFu;\n");
        if (k >= GA_IMIN)
            sp(&c->body, "      if (fw != 0xFFFFFFFFu) { uint o_ = gfast_.w[fw]; for (;;) { uint n_ = uint(%s(int(o_), int(gv))); "
                         "if (n_ == o_) break; uint p_ = atomicCompSwap(gfast_.w[fw], o_, n_); if (p_ == o_) break; o_ = p_; } go = o_; }%s\n",
               k == GA_IMIN ? "min" : "max", hp);
        else sp(&c->body, "      if (fw != 0xFFFFFFFFu) go = %s(gfast_.w[fw], gv);%s\n", ga_fn[k], hp);
    } else {
        sp(&c->body, "      if (ok) go = GMA_%s(uint(ga >> 2), gv);\n", ga_nm[k]);
    }
    if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = go;\n", d); }
    sp(&c->body, "    }\n");
}
// The heap's atomics for RED / ATOM (c->gatom_ops): GMA_<op>(word, value) returns the old word; GMA_CAS(word, compare,
// value); GMA_IMIN / GMA_IMAX (.S32) loop on GMA_CAS. kind 0: the one buffer gmem_; 1: the windows gmem<k>_ (n of
// 2^ws words); 2: the lazy chunks (the draw's direct chunks gdir<k>_ first, then the table; a miss is counted, as a
// store's, and returns 0).
static void gatom_prelude(Ctx *c, Str *s, int kind, int n, int ws, bool direct) {
    for (int k = 0; k < GA_N; k++) {
        if (!(c->gatom_ops & (1u << k)) || k == GA_IMIN || k == GA_IMAX) continue;
        bool cas = k == GA_CAS;
        const char *cv = cas ? "c_, " : "";
        if (kind == 0) {
            sp(s, "#define GMA_%s(i, %sv) %s(gmem_.w[i], %sv)\n", ga_nm[k], cv, ga_fn[k], cv);
        } else if (kind == 1) {
            sp(s, "uint GMA_%s(uint i, %suint v) { uint ch = i >> %du, o = i & 0x%xu;\n", ga_nm[k], cas ? "uint c_, " : "", ws, (1u << ws) - 1);
            for (int j = 0; j < n; j++) sp(s, "  if (ch == %du) return %s(gmem%d_.w[o], %sv);\n", j, ga_fn[k], j, cv);
            sp(s, "  return 0u; }\n");
        } else {
            sp(s, "uint GMA_%s(uint i, %suint v) { uint o;", ga_nm[k], cas ? "uint c_, " : "");
            if (direct)
                for (int j = 0; j < GMEM_DIRECT_MAX; j++) sp(s, " o = i - gd[%d].x; if (o < gd[%d].y) return %s(gdir%d_.w[o], %sv);", j, j, ga_fn[k], j, cv);
            sp(s, " uint c = GMC(i); o = GMO(i); uvec4 e = gchunk[c]; if (o < e.z) { GW p = GW((uint64_t(e.y) << 32) | uint64_t(e.x)); "
                  "return %s(p.w[o], %sv); } gmiss(c, i); return 0u; }\n", ga_fn[k], cv);
        }
    }
    for (int k = GA_IMIN; k <= GA_IMAX; k++)
        if (c->gatom_ops & (1u << k))
            sp(s, "uint GMA_%s(uint i, uint v) { uint o = GMR(i); for (;;) { uint m = uint(%s(int(o), int(v))); if (m == o) return o; "
                  "uint p = GMA_CAS(i, o, m); if (p == o) return o; o = p; } return o; }\n", ga_nm[k], k == GA_IMIN ? "min" : "max");
}

// SUST.B / SUST: a formatted store to a storage image (the P form, RGBA mask), as Ryujinx's SustB / Sust (MIT,
// InstEmitSurface.cs EmitSust; fields InstDecoders.cs InstSustB / InstSust). SUST.B's handle is in register Rc, its
// source found as TEX.B's (bindless_src): a word of a uniform buffer, read by the runtime at draw / dispatch time, or
// a word of the texture handle buffer c[2] from 0x120 (after the 32 texture handles at 0x20: bound image slot k at
// 0x120 + 8k, the slot nvnCommandBufferBindImage fills). SUST's TidB (bits 36-48, a word index into c[2], as bound
// TEX's) names such a slot directly. Every bound surface op in the corpora has TidB 72 + 2k. Coordinates from
// Ra, Ra + 1, ... (the array layer after them), the four components from Rd .. Rd + 3 (registers past RZ read 0),
// stored as float (the image's format converts them). Out of range (clamp IGN; TRAP alike): the store is skipped,
// with an explicit bounds check (robust image access is not something to rely on).
//  - Fail by name: SUST.D / SUST.D.B (none in the corpora), masks other than RGBA, 1D buffers (no texel-buffer
//    path), a c[2] word that is not an image slot (below 0x120, past slot 7, not 8-aligned), a source TEX.B can't
//    use, MSL, a vertex-pipeline stage without vertex stores, and a runtime without storage images
//    (maxwell_storage_images).
// ---- scaled-image stores: which stores may address a resolution-scaled image directly (ShaderImage.scaled; research/
// scaled-coords-20261202.md). Direct is only right when each invocation stores its own pixel: the store coordinate's x
// is computed from the invocation's x ids alone (S2R SR_TID.X / SR_CTAID.X: gl_LocalInvocationID.x, gl_WorkGroupID.x)
// and constants, y likewise from the y ids, an array layer from constants and the z ids, by integer arithmetic. The
// test runs on the program text emitted so far (before glsl_rewrite): the register's last write in the current block -
// back to the label that starts it (a pc state machine `case`, a loop) - must be a plain top-level `rN = <expr>;`, and
// <expr> may hold only registers (traced the same way), the ids, integer literals, constant-buffer words at constant
// offsets, int / uint casts, + - * << >> & | ^ ~ ( ), comparisons and ?:. Anything else - a texture or memory result, a float, a
// predicated or nested write, a label or loop in between, an out parameter - is data: the store keeps the side copy.
// Shader-wide (glsl_finish): shared memory or a barrier (tiles: neighbours' values, workgroup-shaped work) also keeps it.
enum { SC_X = 1, SC_Y = 2, SC_Z = 4, SC_DATA = 8 };
static bool id_start(char ch);
static bool id_char(char ch);
static bool sc_has(const char *l, size_t n, const char *t, size_t tn) {  // t in l[0..n)
    for (size_t i = 0; i + tn <= n; i++) if (!memcmp(l + i, t, tn)) return true;
    return false;
}
static int sc_expr(const char *b, size_t seg, size_t at, const char *e, size_t n, int depth);
static int sc_glob(const char *b, int r, int depth, size_t lim);
static _Thread_local struct { bool on; size_t fwd; uint8_t vis[256]; int8_t memo[256]; size_t lim[256]; } scg;  // (sc_glob's state)
static bool sc_tok(const char *l, size_t n, size_t i, const char *t, size_t tn) {  // whole token t at l[i]
    return i + tn <= n && !memcmp(l + i, t, tn) && (i == 0 || !id_char(l[i - 1])) && (i + tn == n || !id_char(l[i + tn]));
}
// the class of register r's value at body offset at (a line start); seg: where its block starts
static int sc_reg(const char *b, size_t seg, size_t at, int r, int depth) {
    if (depth > 24) return SC_DATA;
    char t[8];
    size_t tn = (size_t)snprintf(t, sizeof t, "r%d", r);
    int nest = 0;  // blocks closed between the line and the store (a write inside one is conditional)
    while (at > seg) {
        size_t le = at - 1, ls = le;  // (b[le] == '\n')
        while (ls > seg && b[ls - 1] != '\n') ls--;
        at = ls;
        const char *l = b + ls;
        size_t n = le - ls, i = 0;
        while (i < n && l[i] == ' ') i++;
        int opens = 0, closes = 0;
        for (size_t j = 0; j < n; j++) opens += l[j] == '{', closes += l[j] == '}';
        // a label or a loop on the store's own level: other paths reach the store. (Inside a block that closes before
        // the store - an earlier store's own texel loop - it doesn't; a write in there is data below anyway.)
        if (nest == 0 && ((n - i >= 5 && !memcmp(l + i, "case ", 5)) || (n - i >= 8 && !memcmp(l + i, "default:", 8)) ||
            sc_has(l, n, "for (", 5) || sc_has(l, n, "do {", 4) || sc_has(l, n, "while", 5) || sc_has(l, n, "goto", 4)))
            return scg.on ? sc_glob(b, r, depth + 1, seg) : SC_DATA;  // (the whole-body test: every write that can reach)
        nest += closes - opens;
        if (nest < 0) nest = 0;  // (left the store's own block outward: an if around it; what's before still runs first)
        bool seen = false, write = false;
        for (size_t j = 0; j < n; j++) {
            if (!sc_tok(l, n, j, t, tn)) continue;
            seen = true;
            size_t q = j + tn;
            while (q < n && l[q] == ' ') q++;
            if (q < n && l[q] == '=' && (q + 1 == n || l[q + 1] != '=')) write = true;
            else if (q + 1 < n && strchr("+-*/%&|^<>", l[q]) && l[q + 1] == '=' && !(strchr("<>", l[q]) && (q + 2 >= n || l[q + 2] != '='))) write = true;
        }
        if (!seen) continue;
        if (sc_has(l, n, "Carry(", 6) || sc_has(l, n, "Borrow(", 7) || sc_has(l, n, "Extended(", 9) || sc_has(l, n, "frexp", 5) ||
            sc_has(l, n, "modf", 4))
            return SC_DATA;  // (out parameters)
        if (!write) continue;
        // the writer: `rN = <expr>;` alone on its line, outside any nested block
        if (nest || opens || closes || i + tn + 3 > n || memcmp(l + i, t, tn) || memcmp(l + i + tn, " = ", 3) || l[n - 1] != ';') return SC_DATA;
        const char *e = l + i + tn + 3;
        size_t en = (size_t)(l + n - 1 - e);
        if (memchr(e, ';', en)) return SC_DATA;
        return sc_expr(b, seg, ls, e, en, depth + 1);
    }
    return scg.on ? sc_glob(b, r, depth + 1, seg) : SC_DATA;  // (no writer in the block: its value comes over a label)
}
static int sc_expr(const char *b, size_t seg, size_t at, const char *e, size_t n, int depth) {
    static const struct { const char *t; int c; } ids[] = {
        {"tid.x", SC_X}, {"tid.y", SC_Y}, {"tid.z", SC_Z}, {"ctaid.x", SC_X}, {"ctaid.y", SC_Y}, {"ctaid.z", SC_Z},
        {"gl_LocalInvocationID.x", SC_X}, {"gl_LocalInvocationID.y", SC_Y}, {"gl_LocalInvocationID.z", SC_Z},
        {"gl_WorkGroupID.x", SC_X}, {"gl_WorkGroupID.y", SC_Y}, {"gl_WorkGroupID.z", SC_Z},
        {"gl_GlobalInvocationID.x", SC_X}, {"gl_GlobalInvocationID.y", SC_Y}, {"gl_GlobalInvocationID.z", SC_Z}};
    int cls = 0;
    for (size_t i = 0; i < n && !(cls & SC_DATA);) {
        char ch = e[i];
        // (comparisons and ?: too: still a function of the same ids and constants - the translator's shift guard
        // `((4u) >= 32u ? 0u : (r8 << (4u)))`)
        if (ch == ' ' || strchr("()+-*&|^~<>=!?:", ch)) { i++; continue; }
        if (ch >= '0' && ch <= '9') {  // 12, 12u, 0x1fu
            i++;
            while (i < n && (id_char(e[i]))) i++;
            continue;
        }
        if (!id_start(ch)) return SC_DATA;
        size_t j = i;
        while (j < n && id_char(e[j])) j++;
        bool hit = false;
        for (size_t k = 0; k < sizeof ids / sizeof ids[0] && !hit; k++) {
            size_t tl = strlen(ids[k].t);
            if (i + tl <= n && !memcmp(e + i, ids[k].t, tl) && (i + tl == n || !id_char(e[i + tl]))) cls |= ids[k].c, i += tl, hit = true;
        }
        if (hit) continue;
        if (e[i] == 'r' && j > i + 1 && e[i + 1] >= '0' && e[i + 1] <= '9') {
            int r = atoi(e + i + 1);
            cls |= sc_reg(b, seg, at, r, depth);
            i = j;
        } else if (e[i] == 'c' && e[i + 1] == 'b' && j > i + 2 && j < n && e[j] == '[') {  // cbN[k][w]: constant offsets only
            size_t q = j;
            for (int br = 0; br < 2; br++) {
                if (q >= n || e[q] != '[') return SC_DATA;
                q++;
                if (q >= n || !(e[q] >= '0' && e[q] <= '9')) return SC_DATA;
                while (q < n && e[q] >= '0' && e[q] <= '9') q++;
                if (q >= n || e[q] != ']') return SC_DATA;
                q++;
            }
            i = q;
        } else if ((j - i == 4 && !memcmp(e + i, "uint", 4)) || (j - i == 3 && !memcmp(e + i, "int", 3))) {
            i = j;
        } else return SC_DATA;
    }
    return cls;
}
// The class of register r at the end of body b (SC_* bits): sust_classify's test, for tests/core/t_core_scaledcoords.c
int gfxhost__mx_sust_reg_class(const char *b, int r) {
    size_t n = strlen(b), seg = 0;
    for (size_t i = 0; i < n; i++) if (b[i] == '\n' && i + 1 < n) {
        size_t q = i + 1;
        while (q < n && b[q] == ' ') q++;
        if (n - q >= 5 && !memcmp(b + q, "case ", 5)) seg = i + 1;
    }
    return r == RZ ? 0 : sc_reg(b, seg, n, r, 0);
}
// The whole-body test, for a store whose pixel math is in another block (a light pass seen in one game: ids in `case 8u`, the
// stores after SSY branches in `case 1048u`). A value that reaches over a label (or a loop head) may come from ANY write
// of the register in the body, so it is the union over every write: each must sit on its block's own level (not inside
// an if / loop: a conditional write is data) as a plain `rN = <expr>;`, and <expr> is classed by the block test at that
// write's position (so a register reused for data elsewhere - r4 = tid.y, later a memory word - doesn't
// matter unless that value can reach). A register on a cycle counts its other writes. Declarations don't count.
static int sc_glob(const char *b, int r, int depth, size_t lim) {
    if (r < 0 || r >= RZ) return 0;
    lim = scg.fwd ? lim : (size_t)-1;  // (forward-only jumps: only writes before the using block can reach it)
    if (scg.memo[r] >= 0 && scg.lim[r] == lim) return scg.memo[r];
    if (scg.vis[r]) return 0;  // (a cycle: the root unions its other writes)
    if (depth > 24) return SC_DATA;
    scg.vis[r] = 1;
    char t[8];
    size_t tn = (size_t)snprintf(t, sizeof t, "r%d", r);
    int cls = 0, lev = 0, base = -1;
    for (const char *q = strstr(b, "case "); q; q = strstr(q + 5, "case ")) {  // base level: the case labels' (else 0)
        const char *ls = q;
        while (ls > b && ls[-1] == ' ') ls--;
        if (ls == b || ls[-1] == '\n') {
            int d = 0;
            for (const char *x = b; x < ls; x++) d += *x == '{' ? 1 : *x == '}' ? -1 : 0;
            base = d;
            break;
        }
    }
    if (base < 0) base = 0;
    size_t seg = 0;
    for (const char *l = b; *l && !(cls & SC_DATA) && (size_t)(l - b) < lim;) {
        const char *le = strchr(l, '\n');
        size_t n = le ? (size_t)(le - l) : strlen(l), i = 0;
        const char *next = le ? le + 1 : l + n;
        int here = lev;
        for (size_t j = 0; j < n; j++) lev += l[j] == '{' ? 1 : l[j] == '}' ? -1 : 0;
        while (i < n && l[i] == ' ') i++;
        if ((n - i >= 5 && !memcmp(l + i, "case ", 5)) || (n - i >= 8 && !memcmp(l + i, "default:", 8))) seg = (size_t)(next - b);
        if ((n - i > 5 && !memcmp(l + i, "uint ", 5)) || (n - i > 4 && !memcmp(l + i, "int ", 4))) { l = next; continue; }
        bool seen = false, write = false;
        for (size_t j = 0; j < n; j++) {
            if (!sc_tok(l, n, j, t, tn)) continue;
            seen = true;
            size_t q = j + tn;
            while (q < n && l[q] == ' ') q++;
            if (q < n && l[q] == '=' && (q + 1 == n || l[q + 1] != '=')) write = true;
            else if (q + 1 < n && strchr("+-*/%&|^<>", l[q]) && l[q + 1] == '=' && !(strchr("<>", l[q]) && (q + 2 >= n || l[q + 2] != '='))) write = true;
        }
        if (seen && (sc_has(l, n, "Carry(", 6) || sc_has(l, n, "Borrow(", 7) || sc_has(l, n, "Extended(", 9) || sc_has(l, n, "frexp", 5) ||
                     sc_has(l, n, "modf", 4)))
            cls |= SC_DATA;
        else if (write) {
            if (here != base || lev != base || i + tn + 3 > n || memcmp(l + i, t, tn) || memcmp(l + i + tn, " = ", 3) || l[n - 1] != ';')
                cls |= SC_DATA;
            else {
                const char *e = l + i + tn + 3;
                size_t en = (size_t)(l + n - 1 - e);
                cls |= memchr(e, ';', en) ? SC_DATA : sc_expr(b, seg, (size_t)(l - b), e, en, depth + 1);
            }
        }
        l = next;
    }
    scg.vis[r] = 0;
    scg.memo[r] = (int8_t)cls, scg.lim[r] = lim;
    return cls;
}
// Forward-only control flow (no loop can carry a later write back): case labels in rising order through the body, and
// every jump target (`pc = Nu;`, the SSY / PBK / PCNT pushes `ssyK = Nu`) above the label of the block that sets it;
// a block that is only `pc = <own label>; continue;` (the exit spin) is allowed. Any other `pc = ` (an indirect jump,
// BRX) but the stack pop (`pc = i_ == 0u ? ssy0 ...`) = not forward-only.
static bool sc_forward(const char *b) {
    long cur = -1, prev = -1;
    bool first = false;  // (the line right after a case label)
    for (const char *l = b; *l;) {
        const char *le = strchr(l, '\n');
        size_t n = le ? (size_t)(le - l) : strlen(l), i = 0;
        const char *next = le ? le + 1 : l + n;
        while (i < n && l[i] == ' ') i++;
        if (n - i >= 5 && !memcmp(l + i, "case ", 5)) {
            cur = strtol(l + i + 5, NULL, 0);
            if (cur <= prev) return false;
            prev = cur, first = true;
            l = next;
            continue;
        }
        for (size_t j = 0; j + 5 <= n; j++) {
            const char *q = l + j;
            size_t skip = 0;
            if (!memcmp(q, "pc = ", 5) && (j == 0 || !id_char(q[-1]))) skip = 5;
            else if ((j == 0 || !id_char(q[-1])) && (!memcmp(q, "ssy", 3) || !memcmp(q, "pbk", 3) || !memcmp(q, "pcnt", 4))) {
                size_t k = !memcmp(q, "pcnt", 4) ? 4 : 3;
                if (j + k >= n || !(q[k] >= '0' && q[k] <= '9')) continue;
                while (j + k < n && q[k] >= '0' && q[k] <= '9') k++;
                if (j + k + 3 > n || memcmp(q + k, " = ", 3)) continue;
                skip = k + 3;
            } else continue;
            const char *v = q + skip;
            if (skip == 5 && !memcmp(v, "i_ == ", 6)) continue;  // (the stack pop: its targets are the pushes)
            if (!(*v >= '0' && *v <= '9')) return false;           // (an indirect jump)
            long t = strtol(v, NULL, 0);
            if (cur < 0) continue;                                 // (the declarations before the first block)
            if (t <= cur && !(skip == 5 && t == cur && first)) return false;
        }
        first = false;
        l = next;
    }
    return true;
}
// sc_glob of register r over body b (SC_* bits; RZ = 0): for tests/core/t_core_scaledcoords.c and glsl_finish
int gfxhost__mx_sust_reg_class_global(const char *b, int r) {
    memset(scg.vis, 0, sizeof scg.vis);
    memset(scg.memo, -1, sizeof scg.memo);
    scg.on = true;
    scg.fwd = 0;
    int cls = r == RZ ? 0 : sc_glob(b ? b : "", r, 0, (size_t)-1);
    scg.on = false;
    return cls;
}
// Register r's class at body offset at (a line start; the store's): the block test, and where the value comes over a
// label, every write that can reach (sc_glob)
int gfxhost__mx_sust_reg_class_at(const char *b, size_t at, int r) {
    b = b ? b : "";
    size_t n = strlen(b), seg = 0;
    if (at > n) at = n;
    for (size_t i = 0; i < at; i++) if ((i == 0 || b[i - 1] == '\n')) {
        size_t q = i;
        while (q < at && b[q] == ' ') q++;
        if (at - q >= 5 && !memcmp(b + q, "case ", 5)) { while (i < at && b[i] != '\n') i++; seg = i + 1 <= at ? i + 1 : at; }
    }
    memset(scg.vis, 0, sizeof scg.vis);
    memset(scg.memo, -1, sizeof scg.memo);
    scg.on = true;
    scg.fwd = sc_forward(b);
    int cls = r == RZ ? 0 : sc_reg(b, seg, at, r, 0);
    scg.on = false;
    return cls;
}
static bool sc_pixel(int x, int y, int z) { return x == SC_X && y == SC_Y && !(z & ~SC_Z); }
// A SUST.B's coordinates (registers a.., n of them) at the end of the body: per pixel or not. Not by the block test:
// glsl_finish runs the whole-body test on the finished body (Ctx.sc_pend).
static bool sust_per_pixel(Ctx *c, int a, int n) {
    if (c->stage != STAGE_COMPUTE || a == RZ || a + n > RZ) return false;
    const char *b = c->body.len ? c->body.buf : "";
    return sc_pixel(gfxhost__mx_sust_reg_class(b, a), gfxhost__mx_sust_reg_class(b, a + 1), n == 3 ? gfxhost__mx_sust_reg_class(b, a + 2) : 0);
}

static void emit_sust(Ctx *c, uint64_t w) {
    uint64_t t13 = w & 0xfff8000000000000ull;
    bool bound = t13 == 0xeb28000000000000ull;
    if (t13 != 0xeb20000000000000ull && !bound) {
        fail(c, "%s: not implemented", t13 == 0xeb30000000000000ull ? "sust.d.b" : "sust.d");
        return;
    }
    int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8), hr = (int)bits(w, 39, 8);
    int dim = (int)bits(w, 33, 3), mask = (int)bits(w, 20, 4), clamp = (int)bits(w, 49, 2);
    static const int8_t ty[6] = {TEXTYPE_1D, -1, TEXTYPE_1D_ARRAY, TEXTYPE_2D, TEXTYPE_2D_ARRAY, TEXTYPE_3D};
    static const char *const gt[6] = {"image1D", NULL, "image1DArray", "image2D", "image2DArray", "image3D"};
    static const int nco[6] = {1, 1, 2, 2, 3, 3};
    if (!c->glsl) { fail(c, "sust.b: GLSL only"); return; }
    if (dim == 1) { fail(c, "sust.b: 1D buffer (no texel-buffer path)"); return; }
    if (dim > 5) { fail(c, "sust.b dim %d", dim); return; }
    if (mask != 15) { fail(c, "sust.b: component mask %#x", mask); return; }
    if (clamp & 1) { fail(c, "sust.b clamp %d", clamp); return; }
    if (c->stage != STAGE_FRAGMENT && c->stage != STAGE_COMPUTE && !maxwell_vertex_stores) {
        fail(c, "sust.b in a vertex-pipeline shader: no vertex stores on this device");
        return;
    }
    if (!maxwell_storage_images) { fail(c, "sust.b: no storage-image path in this runtime"); return; }
    int cb = 0;
    uint32_t off = 0;
    const char *why = NULL;
    size_t wj;
    if (bound) cb = 2, off = (uint32_t)bits(w, 36, 13) * 4;
    else if (!bindless_src(c, hr, &cb, &off, &why, &wj)) {
        // A handle over a label: traced back along every path as TEX.B's (bindless_arms). One source on all of them is
        // the plain handle again (one game's compute shader loads c[2][0x120] at its start, then branches before its
        // SUST.B); several would need a select per store (not seen: fails by name).
        HArm arm[16];
        HselW wr[64];
        int narm = 0, nwr = 0;
        const char *aw = NULL;
        if (strcmp(why, BL_LABEL_WHY) || !bl_arms_on()) { fail(c, "bindless sust: handle from %s", why); return; }
        if (!bindless_arms(c, hr, arm, &narm, wr, &nwr, &aw)) { fail(c, "bindless sust: handle from " BL_LABEL_WHY " (a path: %s)", aw); return; }
        if (narm != 1) { fail(c, "bindless sust: handle from %d sources over a label", narm); return; }
        cb = arm[0].cb, off = arm[0].off;
    }
    if (off & 3) { fail(c, "bindless sust: unaligned handle offset %#x", off); return; }
    if (cb == 2 && (off < IMG_SLOT_BASE || off >= IMG_SLOT_BASE + 8 * IMG_SLOTS || (off - IMG_SLOT_BASE) % 8)) {
        fail(c, "%s: c[2][%#x] is not an image slot", bound ? "sust" : "bindless sust", off);
        return;
    }
    ShaderInfo *info = c->info;
    int k = 0;
    while (k < info->nimg && !(info->img[k].bindless_cbuf == cb && info->img[k].bindless_offset == off)) k++;
    if (k == info->nimg) {
        if (k == IMG_MAX) { fail(c, "too many storage images"); return; }
        info->img[k] = (ShaderImage){.type = (uint8_t)ty[dim], .bindless_cbuf = (uint8_t)cb, .bindless_offset = off};
        info->nimg++;
    } else if (info->img[k].type != ty[dim]) {
        fail(c, "storage image c[%d][%#x] used as two types", cb, off);
        return;
    }
    (void)gt;
    int n = nco[dim];
    char rb[16];
    bool direct = (ty[dim] == TEXTYPE_2D || ty[dim] == TEXTYPE_2D_ARRAY) && c->stage == STAGE_COMPUTE && !gfxhost__mx_no_scaled_stores;
    if (direct && !sust_per_pixel(c, a, n)) {  // (before this store's own lines) the whole-body test at glsl_finish, or the side copy
        if (c->stage == STAGE_COMPUTE && a != RZ && a + n <= RZ && c->sc_npend < (int)(sizeof c->sc_pend / sizeof c->sc_pend[0]))
            c->sc_pend[c->sc_npend].at = (uint32_t)c->body.len, c->sc_pend[c->sc_npend++].kna = (uint16_t)(k << 10 | n << 8 | a);
        else c->img_side |= (uint8_t)(1u << k);
    }
    sp(&c->body, "    { %s ic = %s(", n == 1 ? "int" : n == 2 ? "ivec2" : "ivec3", n == 1 ? "int" : n == 2 ? "ivec2" : "ivec3");
    for (int j = 0; j < n; j++) sp(&c->body, "%sint(%s)", j ? ", " : "", reg(c, a == RZ || a + j >= RZ ? RZ : a + j, rb));
    sp(&c->body, ");\n");
    // Resolution-scaled image, stores straight into it (research/scaled-coords-20261202.md): game texel ic covers the
    // host texels h with floor((h + 0.5) / s) == ic (the inverse of rsc(), so a texelFetch of the same coordinate reads
    // what this store wrote): below 1x one owner texel or none, above 1x up to 4 per axis. Scale 1: the store as written.
    // Compute only, and only images whose every store is per pixel (sust_per_pixel; glsl_finish decides: the others'
    // IMGROW is (1, 1): as written, into the side image the runtime binds them).
    if (direct) {
        info->img[k].scaled = 1;
        sp(&c->body, "      vec4 sv = vec4(");
        for (int j = 0; j < 4; j++) sp(&c->body, "%suintBitsToFloat(%s)", j ? ", " : "", reg(c, d == RZ || d + j >= RZ ? RZ : d + j, rb));
        sp(&c->body, ");\n      vec4 sr = IMGROW%d;\n", k);
        const char *L = n == 3 ? ", ic.z" : "", *IV = n == 3 ? "ivec3" : "ivec2";
        if (n == 3) sp(&c->body, "      if (sr.x == 1.0f && sr.y == 1.0f) { if (all(lessThan(uvec3(ic), uvec3(imageSize(img%d))))) imageStore(img%d, ic, sv); }\n", k, k);
        else sp(&c->body, "      if (sr.x == 1.0f && sr.y == 1.0f) { if (all(lessThan(uvec2(ic), uvec2(imageSize(img%d))))) imageStore(img%d, ic, sv); }\n", k, k);
        if (n == 3) sp(&c->body, "      else if (all(lessThan(uvec2(ic.xy), uvec2(sr.zw))) && uint(ic.z) < uint(imageSize(img%d).z)) {\n", k);
        else sp(&c->body, "      else if (all(lessThan(uvec2(ic.xy), uvec2(sr.zw)))) {\n");
        sp(&c->body, "        ivec2 hs = min(imageSize(img%d).xy, max(ivec2(round(sr.zw * sr.xy)), ivec2(1)));\n"
                     "        ivec2 h0 = ivec2(ceil(vec2(ic.xy) * sr.xy - 0.5f)), h1 = min(ivec2(ceil(vec2(ic.xy + 1) * sr.xy - 0.5f)), min(hs, h0 + 4));\n"
                     "        for (int hy = h0.y; hy < h1.y; hy++) for (int hx = h0.x; hx < h1.x; hx++) imageStore(img%d, %s(hx, hy%s), sv);\n"
                     "      }\n    }\n", k, k, IV, L);
        return;
    }
    if (n == 1) sp(&c->body, "      if (uint(ic) < uint(imageSize(img%d)))", k);
    else sp(&c->body, "      if (all(lessThan(uvec%d(ic), uvec%d(imageSize(img%d)))))", n, n, k);
    sp(&c->body, " imageStore(img%d, ic, vec4(", k);
    for (int j = 0; j < 4; j++) sp(&c->body, "%suintBitsToFloat(%s)", j ? ", " : "", reg(c, d == RZ || d + j >= RZ ? RZ : d + j, rb));
    sp(&c->body, "));\n    }\n");
}


static void emit_texs(Ctx *c, uint64_t w, bool fetch) {
    int d0 = (int)bits(w, 0, 8), d1 = (int)bits(w, 28, 8), a = (int)bits(w, 8, 8), b = (int)bits(w, 20, 8);
    uint32_t index = (uint32_t)bits(w, 36, 13);
    int info = (int)bits(w, 53, 4);
    uint32_t mask = texs_mask(w);
    char ra[16], ra1[16], rb[16], rb1[16];
    const char *A = reg(c, a, ra), *A1 = reg(c, a == RZ ? RZ : a + 1, ra1), *Bv = reg(c, b, rb),
               *B1 = reg(c, b == RZ ? RZ : b + 1, rb1);
    char call[1024];
    int slot;
    if (c->glsl) {
        char gcall[4096];
        if (!glsl_texs(c, w, fetch, &slot, gcall, A, A1, Bv, B1)) return;
        write_tex_result(c, slot, gcall, mask, d0, d1, true, !bits(w, 59, 1));
        return;
    }
    if (!fetch) {
        switch (info) {
        case 0: slot = tex_slot(c, index, TEXTYPE_1D, false, false);
            sprintf(call, "t%d.sample(s%d, %s)", slot, slot, F(A)); break;
        case 1: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "t%d.sample(s%d, %s)", slot, slot, UV2(slot, F(A), F(Bv))); break;
        case 2: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "t%d.sample(s%d, %s, level(0))", slot, slot, UV2(slot, F(A), F(Bv))); break;
        case 3: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "t%d.sample(s%d, %s, level(%s))", slot, slot, UV2(slot, F(A), F(A1)), F(Bv)); break;
        case 4: slot = tex_slot(c, index, TEXTYPE_2D, true, false);
            sprintf(call, "float4(t%d.sample_compare(s%d, %s, %s))", slot, slot, UV2(slot, F(A), F(A1)), F(Bv)); break;
        case 5: slot = tex_slot(c, index, TEXTYPE_2D, true, false);
            sprintf(call, "float4(t%d.sample_compare(s%d, %s, %s, level(%s)))", slot, slot, UV2(slot, F(A), F(A1)), F(B1), F(Bv)); break;
        case 6: slot = tex_slot(c, index, TEXTYPE_2D, true, false);
            sprintf(call, "float4(t%d.sample_compare(s%d, %s, %s, level(0)))", slot, slot, UV2(slot, F(A), F(A1)), F(Bv)); break;
        case 7: slot = tex_slot(c, index, TEXTYPE_2D_ARRAY, false, true);
            sprintf(call, "t%d.sample(s%d, %s, %s)", slot, slot, UV2(slot, F(A1), F(Bv)), ALAYER(A, slot)); break;
        case 8: slot = tex_slot(c, index, TEXTYPE_2D_ARRAY, false, true);
            sprintf(call, "t%d.sample(s%d, %s, %s, level(0))", slot, slot, UV2(slot, F(A1), F(Bv)), ALAYER(A, slot)); break;
        case 9: slot = tex_slot(c, index, TEXTYPE_2D_ARRAY, true, true);
            sprintf(call, "float4(t%d.sample_compare(s%d, %s, %s, %s, level(0)))", slot, slot, UV2(slot, F(A1), F(Bv)), A, F(B1)); break;
        case 10: slot = tex_slot(c, index, TEXTYPE_3D, false, false);
            sprintf(call, "t%d.sample(s%d, float3(%s, %s, %s))", slot, slot, F(A), F(A1), F(Bv)); break;
        case 11: slot = tex_slot(c, index, TEXTYPE_3D, false, false);
            sprintf(call, "t%d.sample(s%d, float3(%s, %s, %s), level(0))", slot, slot, F(A), F(A1), F(Bv)); break;
        case 12: slot = tex_slot(c, index, TEXTYPE_CUBE, false, false);
            sprintf(call, "t%d.sample(s%d, float3(%s, %s, %s))", slot, slot, F(A), F(A1), F(Bv)); break;
        case 13: slot = tex_slot(c, index, TEXTYPE_CUBE, false, false);
            sprintf(call, "t%d.sample(s%d, float3(%s, %s, %s), level(%s))", slot, slot, F(A), F(A1), F(Bv), F(B1)); break;
        default: fail(c, "texs info %d", info); return;
        }
    } else {
        switch (info) {
        case 0: slot = tex_slot(c, index, TEXTYPE_1D, false, false);
            sprintf(call, "t%d.read(uint(%s))", slot, A); break;
        case 1: slot = tex_slot(c, index, TEXTYPE_1D, false, false);
            sprintf(call, "t%d.read(uint(%s), uint(%s))", slot, A, Bv); break;
        case 2: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "t%d.read(%s)", slot, RSC2(c, slot, "uint2(%s, %s)", A, Bv)); break;
        case 4: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "t%d.read(%s)", slot, RSC2(c, slot, "uint2(int2(%s, %s) + int2(int(%s << 28) >> 28, int(%s << 24) >> 28))", A, A1, Bv, Bv)); break;
        case 5: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "t%d.read(%s, uint(%s))", slot, RSC2(c, slot, "uint2(%s, %s)", A, A1), Bv); break;
        case 7: slot = tex_slot(c, index, TEXTYPE_3D, false, false);
            sprintf(call, "t%d.read(uint3(%s, %s, %s))", slot, A, A1, Bv); break;
        case 8: slot = tex_slot(c, index, TEXTYPE_2D_ARRAY, false, true);
            sprintf(call, "t%d.read(%s, uint(%s))", slot, RSC2(c, slot, "uint2(%s, %s)", A1, Bv), A); break;
        case 12: slot = tex_slot(c, index, TEXTYPE_2D, false, false);
            sprintf(call, "t%d.read(%s, uint(%s))", slot, RSC2(c, slot, "uint2(int2(%s, %s) + int2(int(%s << 28) >> 28, int(%s << 24) >> 28))", A, A1, B1, B1), Bv); break;
        case 6: fail(c, "tlds info 6 (multisample: GLSL only)"); return;
        default: fail(c, "tlds info %d", info); return;
        }
    }
    write_tex_result(c, slot, call, mask, d0, d1, true, !bits(w, 59, 1));  // 0xd0/0xd2: .F16 results
}

// TEX (full form): coordinates from consecutive registers at gpr8, extra parameters at gpr20.
static void emit_tex(Ctx *c, uint64_t w, bool bindless) {
    int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8), b = (int)bits(w, 20, 8);
    uint32_t index = bindless ? 0 : (uint32_t)bits(w, 36, 13);
    int target = (int)bits(w, 29, 2);
    bool array = bits(w, 28, 1), dc = bits(w, 50, 1), aoffi = bindless ? bits(w, 36, 1) : bits(w, 54, 1);
    uint32_t mask = (uint32_t)bits(w, 31, 4);
    int lod_mode = bindless ? (int)bits(w, 37, 3) : (int)bits(w, 55, 3);  // 0 none, 1 lz, 2 lb, 3 ll, 6 lba, 7 lla
    int type = target == 0 ? (array ? TEXTYPE_1D_ARRAY : TEXTYPE_1D)
             : target == 1 ? (array ? TEXTYPE_2D_ARRAY : TEXTYPE_2D)
             : target == 2 ? TEXTYPE_3D
                           : (array ? TEXTYPE_CUBE_ARRAY : TEXTYPE_CUBE);
    int ncoord = target == 0 ? 1 : target == 1 ? 2 : 3;
    // TEX.B: the handle is the first register at gpr20, the extra parameters follow it (Ryujinx EmitTex: Rb() first)
    int slot = bindless ? bindless_slot(c, "tex", b, type, dc, array, false) : tex_slot(c, index, type, dc, array);
    if (slot < 0) return;
    if (bindless) b++;
    if (c->glsl) {  // same register layout as below
        char cs[3][40], lay[96], lodv[48], offv[96], drv[48], gcall[4096];
        const char *co[3], *layp = NULL, *lodp = NULL, *offp = NULL, *drp = NULL;
        int ar2 = a, p2 = b, lk = 0;
        if (array) { sprintf(lay, "min(uint(r%d), uint(tsize%d(0).z) - 1u)", a, slot); c->reg_used[a] = 1; ar2 = a + 1; layp = lay; }
        for (int i = 0; i < ncoord; i++) { sprintf(cs[i], "as_type<float>(r%d)", ar2 + i); c->reg_used[ar2 + i] = 1; co[i] = cs[i]; }
        if (lod_mode == 2 || lod_mode == 3 || lod_mode == 6 || lod_mode == 7) {
            c->reg_used[p2] = 1;
            sprintf(lodv, "as_type<float>(r%d)", p2);
            lodp = lodv;
            lk = lod_mode == 2 || lod_mode == 6 ? 2 : 1;
            p2++;
        } else if (lod_mode == 1) {
            lk = 1;
            lodp = "0.0f";
        }
        if (aoffi) { c->reg_used[p2] = 1; sprintf(offv, "int2(int(r%d << 28) >> 28, int(r%d << 24) >> 28)", p2, p2); offp = offv; p2++; }
        if (dc) { c->reg_used[p2] = 1; sprintf(drv, "as_type<float>(r%d)", p2); drp = drv; p2++; }
        glsl_sample(c, gcall, slot, co, layp, drp, lk, lodp, offp);
        write_tex_result(c, slot, gcall, mask, d, RZ, false, false);
        return;
    }
    char coords[256] = "", layer[64] = "", tmp[64];
    int ar = a;
    // the hardware clamps the array index to the layer count
    if (array) { sprintf(layer, "min(uint(r%d), t%d.get_array_size() - 1u)", a, slot); c->reg_used[a] = 1; ar = a + 1; }
    for (int i = 0; i < ncoord; i++) {
        sprintf(tmp, "%sas_type<float>(r%d)", i ? ", " : "", ar + i);
        c->reg_used[ar + i] = 1;
        strcat(coords, tmp);
    }
    int pr = b;
    char lod[96] = "", dref[64] = "", off[128] = "";
    if (lod_mode == 2 || lod_mode == 3 || lod_mode == 6 || lod_mode == 7) {
        c->reg_used[pr] = 1;
        sprintf(lod, lod_mode == 2 || lod_mode == 6 ? ", bias(as_type<float>(r%d))" : ", level(as_type<float>(r%d))", pr);
        pr++;
    } else if (lod_mode == 1) {
        strcpy(lod, ", level(0)");
    }
    if (aoffi) {
        c->reg_used[pr] = 1;
        sprintf(off, ", int2(int(r%d << 28) >> 28, int(r%d << 24) >> 28)", pr, pr);
        pr++;
    }
    if (dc) { c->reg_used[pr] = 1; sprintf(dref, "as_type<float>(r%d)", pr); pr++; }
    const char *vec = ncoord == 1 ? "" : ncoord == 2 ? "float2" : "float3";
    char cexpr[420], call[1024];
    if (ncoord == 2 && c->stage != STAGE_VERTEX) { snprintf(cexpr, sizeof cexpr, "uvs(float2(%s), rscale[%d])", coords, slot + 1); c->uses_rscale = true; }
    else snprintf(cexpr, sizeof cexpr, "%s(%s)", vec, coords);
    if (dc)
        sprintf(call, "float4(t%d.sample_compare(s%d, %s%s%s, %s%s%s))", slot, slot, cexpr, array ? ", " : "",
                layer, dref, lod, off);
    else
        sprintf(call, "t%d.sample(s%d, %s%s%s%s%s)", slot, slot, cexpr, array ? ", " : "", layer, lod, off);
    write_tex_result(c, slot, call, mask, d, RZ, false, false);
}

// ------------------------------------------------------------------ texture gather, LOD query
// TLD4 / TLD4S (gather) and TMML (LOD query). Fields and operand order as in Ryujinx's decoder (MIT;
// Ryujinx.Graphics.Shader Decoders/InstDecoders.cs, Instructions/InstEmitTexture.cs EmitTld4 / EmitTexs / EmitTmml)
// and envytools (gm107.c). The register operands are consecutive from Ra and from Rb; past RZ they read 0.
static int rnext(int r, int i) { return r == RZ || r + i >= RZ ? RZ : r + i; }

// TXD: a lookup with explicit derivatives (textureGrad / gradient2d), 2D and 2D array. Fields and the Ra layout as in
// Ryujinx (MIT, InstDecoders.cs InstTxd, InstEmitTexture.cs EmitTxd): Ra holds the coordinates, then a word with the
// array index in its low 16 bits (and the offsets above, .TOFF); the components in the mask go to Dest, Dest + 1, ..
// The derivatives in Rb are interleaved per coordinate: dPdx.x, dPdy.x, dPdx.y, dPdy.y. That is the order Mesa's
// nouveau codegen (NVC0LoweringPass::handleTXD) and NAK (nak_nir_lower_tex.c, SM50+) give the hardware, both MIT;
// Ryujinx reads them as dPdx.xy then dPdy.xy. Dynamic resolution scales the derivatives as uvs() does the coordinates.
static void emit_txd(Ctx *c, uint64_t w) {
    int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8), b = (int)bits(w, 20, 8), dim = (int)bits(w, 28, 3);
    uint32_t index = (uint32_t)bits(w, 36, 13), mask = (uint32_t)bits(w, 31, 4);
    if (bits(w, 35, 1)) { fail(c, "txd with offsets"); return; }
    if (bits(w, 50, 1)) { fail(c, "txd lod clamp"); return; }
    if (bits(w, 51, 3) != 7) { fail(c, "txd with a predicate destination"); return; }
    if (dim != 2 && dim != 3) { fail(c, "txd dim %d", dim); return; }
    bool array = dim == 3;
    int slot = tex_slot(c, index, array ? TEXTYPE_2D_ARRAY : TEXTYPE_2D, false, array);
    if (slot < 0) return;
    char r[7][16], fv[6][40], lay[128] = "", lw[48], g[2][160], P[800], call[1400];
    const char *rv[7];
    for (int i = 0; i < 3; i++) rv[i] = reg(c, rnext(a, i), r[i]);
    for (int i = 0; i < 4; i++) rv[3 + i] = reg(c, rnext(b, i), r[3 + i]);
    for (int i = 0; i < 6; i++) sprintf(fv[i], "as_type<float>(%s)", rv[i < 2 ? i : i + 1]);
    if (array) { sprintf(lw, "(%s & 0xFFFFu)", rv[2]); strcpy(lay, ALAYER(lw, slot)); }
    bool fs = c->stage != STAGE_VERTEX;
    if (fs) c->uses_rscale = true;
    for (int k = 0; k < 2; k++)  // dPdx = (Rb, Rb + 2), dPdy = (Rb + 1, Rb + 3)
        snprintf(g[k], sizeof g[k], fs ? "(%s2(%s, %s) * rscale[%d].zw)" : "%s2(%s, %s)", c->glsl ? "vec" : "float", fv[2 + k],
                 fv[4 + k], slot + 1);
    const char *uv = UV2(slot, fv[0], fv[1]);
    if (c->glsl) {
        if (array) snprintf(P, sizeof P, "vec3(%s, float(%s))", uv, lay); else snprintf(P, sizeof P, "%s", uv);
        snprintf(call, sizeof call, "textureGrad(t%d, %s, %s, %s)", slot, P, g[0], g[1]);
    } else {
        snprintf(call, sizeof call, "t%d.sample(s%d, %s%s%s, gradient2d(%s, %s))", slot, slot, uv, array ? ", " : "", lay, g[0], g[1]);
    }
    write_tex_result(c, slot, call, mask, d, RZ, false, false);
}

// A gather offset: 6-bit signed texel offsets, x in bits 0-5 and y in bits 8-13 of the register; with per-texel
// offsets (PTP) texel k's pair is in bytes 2 (k & 1) and 2 (k & 1) + 1 of the k / 2-th register.
static const char *gather_off(Ctx *c, int r, int k, char *buf) {
    char rb[16];
    const char *v = reg(c, r, rb);
    sprintf(buf, "int2(int(%s << %d) >> 26, int(%s << %d) >> 26)", v, 26 - 16 * (k & 1), v, 18 - 16 * (k & 1));
    return buf;
}

// GLSL gather on slot `slot` (2D, cube, their arrays): co / layer / off as glsl_sample (offsets move the coordinates,
// level 0's size: offsets beyond the device's minTexelGatherOffset / maxTexelGatherOffset, -8 / 7 on Mali, and no
// shaderImageGatherExtended needed); dref: the depth reference of a shadow slot; comp: the component of a plain one.
// GLSL's texel order (i0 j1, i1 j1, i1 j0, i0 j0) is the hardware's. out: 4096 bytes.
static void glsl_gather(Ctx *c, char *out, int slot, const char *const *co, const char *layer, const char *dref,
                        const char *off, int comp) {
    if (c->fail) { strcpy(out, "vec4(0.0f)"); return; }
    const ShaderTexture *t = &c->info->tex[slot];
    int type = t->type;
    bool cube = type == TEXTYPE_CUBE || type == TEXTYPE_CUBE_ARRAY, arr = type == TEXTYPE_2D_ARRAY || type == TEXTYPE_CUBE_ARRAY;
    if (type != TEXTYPE_2D && !arr && !cube) { fail(c, "tld4 %s", tex_type_name(type)); strcpy(out, "vec4(0.0f)"); return; }
    int n = cube ? 3 : 2;
    char xs[1600], xn[1700], P[2100], nzb[3][600];
    const char *nz[3];
    glsl_coord(c, xs, slot, n, cube, glsl_nan_zero(c, co, n, nzb, nz), off, "0");
    // (maxwell_glsl_gather_nudge_bits) + half a subtexel of level 0 in the host texture's texels (after uvs(): the
    // footprint is picked there): Maxwell's rounding for drivers without it (shader.h). 2D and 2D arrays only.
    int nb = maxwell_glsl_gather_nudge_bits;
    if (nb > 0 && nb < 24 && !cube) {
        int k = snprintf(xn, sizeof xn, "(%s + vec2(%.9gf) / vec2(tsize%d(0).xy))", xs, ldexp(1.0, -(nb + 1)), slot);
        if (k > 0 && (size_t)k < sizeof xs) strcpy(xs, xn);
        else fail(c, "tld4 coordinates too long");
    }
    if (arr) snprintf(P, sizeof P, "vec%d(%s, float(%s))", n + 1, xs, layer ? layer : "0u");
    else snprintf(P, sizeof P, "%s", xs);
    if (t->shadow) snprintf(out, 4096, "textureGather(t%d, %s, %s)", slot, P, dref ? dref : "0.0f");
    else if (glsl_stencil_slot(c, slot)) snprintf(out, 4096, "uintBitsToFloat(textureGather(t%d, %s, %d))", slot, P, comp);
    else snprintf(out, 4096, "textureGather(t%d, %s, %d)", slot, P, comp);
}

// MSL gather on slot `slot`: cexpr the coordinate vector, layer / dref / off or NULL. out: 4096 bytes.
static void msl_gather(Ctx *c, char *out, int slot, const char *cexpr, const char *layer, const char *dref,
                       const char *off, int comp) {
    int type = c->info->tex[slot].type;
    bool cube = type == TEXTYPE_CUBE || type == TEXTYPE_CUBE_ARRAY;
    char a[3000];
    int l = snprintf(a, sizeof a, "s%d, %s", slot, cexpr);
    if (layer) l += snprintf(a + l, sizeof a - l, ", %s", layer);
    if (c->info->tex[slot].shadow) {
        l += snprintf(a + l, sizeof a - l, ", %s", dref ? dref : "0.0f");
        if (off && !cube) snprintf(a + l, sizeof a - l, ", %s", off);
        snprintf(out, 4096, "t%d.gather_compare(%s)", slot, a);
    } else {
        if (!cube) l += snprintf(a + l, sizeof a - l, ", %s", off ? off : "int2(0)");
        snprintf(a + l, sizeof a - l, ", component::%c", "xyzw"[comp & 3]);
        snprintf(out, 4096, "t%d.gather(%s)", slot, a);
    }
}

// One gather (TLD4 / TLD4S) into `call` (4096 bytes): coordinate registers cr[ncoord], the layer register (array
// slots) or -1, the offset registers or -1 (ptp: two, each texel its own offset), the depth reference register or -1
static void emit_gather(Ctx *c, char *call, int slot, const int *cr, int ncoord, int lr, int or0, int or1, bool ptp,
                        int dr, int comp) {
    char cb[3][48], lay[128], drb[48], ob[4][96], rr[16];
    const char *co[3], *layp = NULL, *drp = NULL;
    for (int i = 0; i < ncoord; i++) { sprintf(cb[i], "as_type<float>(%s)", reg(c, cr[i], rr)); co[i] = cb[i]; }
    if (lr >= 0) {
        if (c->glsl) sprintf(lay, "min(uint(%s), uint(tsize%d(0).z) - 1u)", reg(c, lr, rr), slot);
        else sprintf(lay, "min(uint(%s), t%d.get_array_size() - 1u)", reg(c, lr, rr), slot);
        layp = lay;
    }
    if (dr >= 0) { sprintf(drb, "as_type<float>(%s)", reg(c, dr, rr)); drp = drb; }
    int nk = ptp ? 4 : 1;
    for (int k = 0; k < nk; k++) if (or0 >= 0) gather_off(c, k < 2 ? or0 : or1, k, ob[k]);
    char g[4][4096];
    char cexpr[600] = "";
    if (!c->glsl) {
        char cs[300];
        snprintf(cs, sizeof cs, ncoord == 2 ? "%s, %s" : "%s, %s, %s", co[0], co[1], ncoord > 2 ? co[2] : "");
        if (ncoord == 2 && c->stage != STAGE_VERTEX) { snprintf(cexpr, sizeof cexpr, "uvs(float2(%s), rscale[%d])", cs, slot + 1); c->uses_rscale = true; }
        else snprintf(cexpr, sizeof cexpr, "float%d(%s)", ncoord, cs);
    }
    for (int k = 0; k < nk; k++) {
        const char *off = or0 >= 0 ? ob[k] : NULL;
        if (c->glsl) glsl_gather(c, g[k], slot, co, layp, drp, off, comp);
        else msl_gather(c, g[k], slot, cexpr, layp, drp, off, comp);
    }
    // per-texel offsets: texel k is the i0 j0 texel (w) of the footprint at its own offset (GLSL textureGatherOffsets)
    if (ptp) snprintf(call, 4096, "%s(%s.w, %s.w, %s.w, %s.w)", c->glsl ? "vec4" : "float4", g[0], g[1], g[2], g[3]);
    else strcpy(call, g[0]);
}

// TLD4 Rd, Ra, Rb, tex (gather). Ra: the layer (arrays), then the coordinates; Rb: the offset register (AOFFI) or
// two (PTP), then the depth reference (DC). The result's components in mask order go to Rd, Rd + 1, ...
// TLD / TLD.B: a texel fetch at integer coordinates, as Ryujinx's EmitTex with IntCoords (MIT). Registers: the array
// layer then the coordinates from gpr8; from gpr20 the handle (TLD.B), the level (.LL; else level 0), the packed
// offsets (.AOFFI: 4-bit signed, x in bits 0-3, y 4-7, z 8-11). Multisample fetches fail by name, as cube ones; a
// bindless 1D fetch with nothing else is taken by Ryujinx for a texture buffer, which isn't modelled: fails by name.
static void emit_tld(Ctx *c, uint64_t w, bool bindless) {
    int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8), b = (int)bits(w, 20, 8);
    uint32_t index = bindless ? 0 : (uint32_t)bits(w, 36, 13), mask = (uint32_t)bits(w, 31, 4);
    int dim = (int)bits(w, 28, 3), target = dim >> 1, dpred = (int)bits(w, 51, 3);
    bool array = dim & 1, ll = bits(w, 55, 1), aoffi = bits(w, 35, 1), ms = bits(w, 50, 1);
    const char *bl = bindless ? "bindless " : "";
    if (dpred != PT) { c->pred_used[dpred] = 1; sp(&c->body, "    p%d = true;\n", dpred); }  // (resident: no sparse textures)
    if (d == RZ) return;
    if (ms) { fail(c, "%stld ms", bl); return; }
    if (target == 3) { fail(c, "%stld cube", bl); return; }
    if (target == 2 && array) { fail(c, "%stld 3d array", bl); return; }
    if (bindless && target == 0 && !array && !ll && !aoffi) { fail(c, "bindless tld 1d (a texture buffer)"); return; }
    int type = target == 0 ? (array ? TEXTYPE_1D_ARRAY : TEXTYPE_1D) : target == 1 ? (array ? TEXTYPE_2D_ARRAY : TEXTYPE_2D) : TEXTYPE_3D;
    int ncoord = target + 1;
    int slot = bindless ? bindless_slot(c, "tld", b, type, false, array, false) : tex_slot(c, index, type, false, array);
    if (slot < 0) return;
    int ia = 0, ib = bindless ? 1 : 0;
    int lr = array ? rnext(a, ia++) : -1, cr[3];
    for (int i = 0; i < ncoord; i++) cr[i] = rnext(a, ia++);
    int lodr = ll ? rnext(b, ib++) : -1, offr = aoffi ? rnext(b, ib++) : -1;
    char rb[6][16], X[3][160], L[48], lay[48], in[600], call[1024];
    for (int i = 0; i < ncoord; i++) {
        const char *x = reg(c, cr[i], rb[i]);
        if (offr >= 0) snprintf(X[i], sizeof X[i], "(int(%s) + (int(%s << %d) >> 28))", x, reg(c, offr, rb[3]), 28 - 4 * i);
        else snprintf(X[i], sizeof X[i], "int(%s)", x);
    }
    if (lodr >= 0) snprintf(L, sizeof L, "int(%s)", reg(c, lodr, rb[4])); else strcpy(L, "0");
    if (array) snprintf(lay, sizeof lay, "int(%s)", reg(c, lr, rb[5]));
    if (target == 1) snprintf(in, sizeof in, "%s", RSC2(c, slot, "uint2(int2(%s, %s))", X[0], X[1]));
    if (c->glsl) {
        if (target == 0) snprintf(call, sizeof call, array ? "texelFetch(t%d, ivec2(%s, %s), %s)" : "texelFetch(t%d, %s%.0s, %s)", slot, X[0], array ? lay : "", L);
        else if (target == 1 && array) snprintf(call, sizeof call, "texelFetch(t%d, ivec3(ivec2(%s), %s), %s)", slot, in, lay, L);
        else if (target == 1) snprintf(call, sizeof call, "texelFetch(t%d, ivec2(%s), %s)", slot, in, L);
        else snprintf(call, sizeof call, "texelFetch(t%d, ivec3(%s, %s, %s), %s)", slot, X[0], X[1], X[2], L);
    } else {
        if (target == 0 && array) snprintf(call, sizeof call, "t%d.read(uint(%s), uint(%s), uint(%s))", slot, X[0], lay, L);
        else if (target == 0) snprintf(call, sizeof call, "t%d.read(uint(%s), uint(%s))", slot, X[0], L);
        else if (target == 1 && array) snprintf(call, sizeof call, "t%d.read(%s, uint(%s), uint(%s))", slot, in, lay, L);
        else if (target == 1) snprintf(call, sizeof call, "t%d.read(%s, uint(%s))", slot, in, L);
        else snprintf(call, sizeof call, "t%d.read(uint3(int3(%s, %s, %s)), uint(%s))", slot, X[0], X[1], X[2], L);
    }
    write_tex_result(c, slot, call, mask, d, RZ, false, false);
}

// TLD4.B: the offset mode and component at bits 36-39 in place of the texture index's, the handle the first register
// at gpr20 (Ryujinx EmitTld4: Rb() first)
static void emit_tld4(Ctx *c, uint64_t w, bool bindless) {
    int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8), b = (int)bits(w, 20, 8);
    uint32_t index = bindless ? 0 : (uint32_t)bits(w, 36, 13), mask = (uint32_t)bits(w, 31, 4);
    int dim = (int)bits(w, 28, 3), dpred = (int)bits(w, 51, 3);
    int toff = bindless ? (int)bits(w, 36, 2) : (int)bits(w, 54, 2), comp = bindless ? (int)bits(w, 38, 2) : (int)bits(w, 56, 2);
    bool array = dim & 1, dc = bits(w, 50, 1);
    if (dpred != PT) { c->pred_used[dpred] = 1; sp(&c->body, "    p%d = true;\n", dpred); }  // (resident: no sparse textures)
    if (d == RZ) return;
    if (toff == 3) { fail(c, "tld4 offset mode 3"); return; }
    int target = dim >> 1;
    if (target == 0 || target == 2) { fail(c, "tld4 %s", target ? "3d" : "1d"); return; }  // (no 1D / 3D gather)
    int type = target == 1 ? (array ? TEXTYPE_2D_ARRAY : TEXTYPE_2D) : (array ? TEXTYPE_CUBE_ARRAY : TEXTYPE_CUBE);
    int ncoord = target == 1 ? 2 : 3;
    int slot = bindless ? bindless_slot(c, "tld4", b, type, dc, array, false) : tex_slot(c, index, type, dc, array);
    if (slot < 0) return;
    int ia = 0, ib = bindless ? 1 : 0, cr[3], lr = -1;
    if (array) lr = rnext(a, ia++);
    for (int i = 0; i < ncoord; i++) cr[i] = rnext(a, ia++);
    int or0 = toff ? rnext(b, ib++) : -1, or1 = toff == 2 ? rnext(b, ib++) : -1;
    int dr = dc ? rnext(b, ib++) : -1;
    char call[4096];
    emit_gather(c, call, slot, cr, ncoord, lr, or0, or1, toff == 2, dr, comp);
    write_tex_result(c, slot, call, mask, d, RZ, false, false);
}

// TLD4S Rd, Ra, Rb, tex (2D gather, TEXS-style result: two components to Rd / Rd + 1, two more to Rd2 / Rd2 + 1, or
// .F16: packed into Rd and Rd2). Coordinates Ra, Rb; with an offset or a depth compare Ra, Ra + 1, then Rb: the
// offset, the depth reference.
static void emit_tld4s(Ctx *c, uint64_t w) {
    int d0 = (int)bits(w, 0, 8), d1 = (int)bits(w, 28, 8), a = (int)bits(w, 8, 8), b = (int)bits(w, 20, 8);
    uint32_t index = (uint32_t)bits(w, 36, 13);
    int comp = (int)bits(w, 52, 2);
    bool aoffi = bits(w, 51, 1), dc = bits(w, 50, 1), f16 = bits(w, 55, 1);
    if (d0 == RZ && d1 == RZ) return;
    uint32_t mask = d1 == RZ ? 3 : 15;
    int slot = tex_slot(c, index, TEXTYPE_2D, dc, false);
    int cr[2], ib = 0;
    cr[0] = a;
    cr[1] = (dc || aoffi) ? rnext(a, 1) : rnext(b, ib++);
    int or0 = aoffi ? rnext(b, ib++) : -1, dr = dc ? rnext(b, ib++) : -1;
    char call[4096];
    emit_gather(c, call, slot, cr, 2, -1, or0, -1, false, dr, comp);
    write_tex_result(c, slot, call, mask, d0, d1, true, f16);
}

// TMML Rd, Ra, tex (LOD query). Ra: the layer (arrays: not part of the query), then the coordinates. Components x
// and y are the computed LOD and the level accessed (GLSL's y and x: the order is the inverse), as 8.8 fixed point;
// z and w read 0 (Ryujinx EmitTmml). Only fragment shaders have derivatives: elsewhere both are 0.
static void emit_tmml(Ctx *c, uint64_t w, bool bindless) {
    int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8);
    uint32_t index = bindless ? 0 : (uint32_t)bits(w, 36, 13), mask = (uint32_t)bits(w, 31, 4);
    int dim = (int)bits(w, 28, 3), target = dim >> 1;
    bool array = dim & 1;
    if (d == RZ) return;
    int type = target == 0 ? (array ? TEXTYPE_1D_ARRAY : TEXTYPE_1D)
             : target == 1 ? (array ? TEXTYPE_2D_ARRAY : TEXTYPE_2D)
             : target == 2 ? TEXTYPE_3D
                           : (array ? TEXTYPE_CUBE_ARRAY : TEXTYPE_CUBE);
    if (type == TEXTYPE_3D && array) { fail(c, "tmml 3d array"); return; }
    int ncoord = target == 0 ? 1 : target == 1 ? 2 : 3;
    // TMML.B: the handle is the register at gpr20 (Ryujinx EmitTmml: Rb())
    int slot = bindless ? bindless_slot(c, "tmml", (int)bits(w, 20, 8), type, false, array, true) : tex_slot_lod(c, index, type, array);
    if (slot < 0) return;
    int ia = array ? 1 : 0;
    char cb[3][48], rr[16];
    const char *co[3];
    for (int i = 0; i < ncoord; i++) { sprintf(cb[i], "as_type<float>(%s)", reg(c, rnext(a, ia + i), rr)); co[i] = cb[i]; }
    bool fs = c->stage == STAGE_FRAGMENT;
    if (c->glsl) {
        char xs[1600];
        if (fs) glsl_coord(c, xs, slot, ncoord, type == TEXTYPE_CUBE || type == TEXTYPE_CUBE_ARRAY, co, NULL, "0");
        if (fs) sp(&c->body, "    { vec2 lq = textureQueryLod(t%d, %s);\n", slot, xs);
        else sp(&c->body, "    { vec2 lq = vec2(0.0f);\n");
    } else {
        if (ncoord == 1) { fail(c, "tmml 1d"); return; }  // (MSL: no LOD query on 1D textures)
        char cs[300], ce[600];
        snprintf(cs, sizeof cs, ncoord == 2 ? "%s, %s" : "%s, %s, %s", co[0], co[1], ncoord > 2 ? co[2] : "");
        if (ncoord == 2) { snprintf(ce, sizeof ce, "uvs(float2(%s), rscale[%d])", cs, slot + 1); if (fs) c->uses_rscale = true; }
        else snprintf(ce, sizeof ce, "float3(%s)", cs);
        if (fs) sp(&c->body, "    { float2 lq = float2(t%d.calculate_clamped_lod(s%d, %s), t%d.calculate_unclamped_lod(s%d, %s));\n",
                   slot, slot, ce, slot, slot, ce);
        else sp(&c->body, "    { float2 lq = float2(0.0f);\n");
    }
    int n = 0;
    for (int k = 0; k < 4; k++) {
        if (!(mask & (1u << k))) continue;
        int r = rnext(d, n++);
        if (r == RZ) break;
        c->reg_used[r] = 1;
        sp(&c->body, "      r%d = %s;\n", r, k == 0 ? "uint(int(lq.y * 256.0f))" : k == 1 ? "uint(int(lq.x * 256.0f))" : "0u");
    }
    sp(&c->body, "    }\n");
}

// ------------------------------------------------------------------ instruction translation
// A push / pop on stack `n` (ssy, pbk, pcnt). GLSL (maxwell_glsl_stack_vars, shader.h): 16 named variables, the
// index masked; otherwise (and MSL) an array of 16.
// The GPU keeps SSY, PBK and PCNT entries on ONE stack: a SYNC / BRK / CONT returns to the latest entry of its own kind
// and drops every entry pushed after it (CONT keeps its PCNT). Three separate stacks keep those entries: a loop left by
// a BRK from inside an SSY region leaves its SSY behind, and the next outer SYNC pops it and re-enters the loop until
// the pc loop's guard ends it (3D World + Bowser's Fury water: a ray march; idea from 3DWorldRecomp ea57e6e4, MIT,
// reimplemented). So in a program that pushes more than one kind (c->mixed_flow), each entry carries the other two
// stacks' depths at its push (the target in bits 0-19, a target past 0xfffff clamped there: no case, the exit; the
// depths in bits 20-24 and 25-29), and its pop restores them. Programs with one kind keep the plain entries.
static void stack_others(const char *n, const char **a, const char **b) {  // (ssy: pbk pcnt; pbk: ssy pcnt; pcnt: ssy pbk)
    *a = n[0] == 's' ? "pbk" : "ssy";
    *b = n[1] == 'c' ? "pbk" : "pcnt";
}
static void stack_push(Ctx *c, const char *n, uint32_t v) {
    if (c->static_stacks) return;  // (its pops know their target)
    char e[96];
    if (c->mixed_flow) {
        const char *a, *b;
        stack_others(n, &a, &b);
        snprintf(e, sizeof e, "(%uu | ((%s_n & 31u) << 20) | ((%s_n & 31u) << 25))", v > 0xfffffu ? 0xfffffu : v, a, b);
    } else
        snprintf(e, sizeof e, "%uu", v);
    if (!c->glsl || !maxwell_glsl_stack_vars) { sp(&c->body, "    %s[%s_n++] = %s;\n", n, n, e); return; }
    if (c->mixed_flow) {
        sp(&c->body, "    { uint i_ = (%s_n++) & 15u; uint e_ = %s;", n, e);
        for (int k = 0; k < 16; k++) sp(&c->body, " %sif (i_ == %du) %s%d = e_;", k ? "else " : "", k, n, k);
        sp(&c->body, " }\n");
        return;
    }
    sp(&c->body, "    { uint i_ = (%s_n++) & 15u;", n);
    for (int k = 0; k < 16; k++) sp(&c->body, " %sif (i_ == %du) %s%d = %uu;", k ? "else " : "", k, n, k, v);
    sp(&c->body, " }\n");
}
static void stack_pop(Ctx *c, const char *n, bool keep, uint32_t pc) {  // keep: the top stays (CONT)
    if (c->static_stacks) { sp(&c->body, "    pc = %uu; continue;\n", c->pop_target[pc / 8]); return; }
    const char *a = NULL, *b = NULL;
    if (c->mixed_flow) stack_others(n, &a, &b);
    if (!c->glsl || !maxwell_glsl_stack_vars) {
        if (c->mixed_flow)
            sp(&c->body, keep ? "    { uint e_ = %s[%s_n - 1]; " : "    { uint e_ = %s[--%s_n]; ", n, n);
        else {
            sp(&c->body, keep ? "    pc = %s[%s_n - 1]; continue;\n" : "    pc = %s[--%s_n]; continue;\n", n, n);
            return;
        }
    } else {
        sp(&c->body, keep ? "    { uint i_ = (%s_n - 1u) & 15u; %s = " : "    { uint i_ = (--%s_n) & 15u; %s = ", n,
           c->mixed_flow ? "uint e_" : "pc");
        for (int k = 0; k < 15; k++) sp(&c->body, "i_ == %du ? %s%d : ", k, n, k);
        sp(&c->body, "%s15;%s", n, c->mixed_flow ? " " : " } continue;\n");
        if (!c->mixed_flow) return;
    }
    sp(&c->body, "%s_n = (e_ >> 20) & 31u; %s_n = (e_ >> 25) & 31u; pc = e_ & 0xfffffu; } continue;\n", a, b);
}

// (GLSL, NXGLUE_DEBUG_FEATURE=gmem_ssbo: maxwell_gmem_ssbo) An LDG whose address is storage slot k's descriptor (driver
// constants c0, the stage's window: gss_plan) plus an offset reads that slot's own storage buffer GS<k> (binding
// GSS_BINDING + k), which the runtime binds over the slot's range; the descriptor's unused fourth word says where the
// slot's address sits in that binding (exec.c gss_prepare). Opens `{ ulong gso = ...; if (inside) { ... } else {`:
// the caller emits the usual heap access (or zeros, without a heap) and closes both.
static void gss_load(Ctx *c, int k, const char *addr, int size, int nw, int d) {
    uint32_t base = (c->stage == STAGE_FRAGMENT ? 0x510u : 0x110u) + 16u * (uint32_t)k;
    char lo[64], hi[64], bias[64];
    cbuf_ref(c, 0, base, NULL, lo);
    cbuf_ref(c, 0, base + 4, NULL, hi);
    cbuf_ref(c, 0, base + 12, NULL, bias);
    c->gss_used |= (uint16_t)(1u << k);
    sp(&c->body, "    { ulong gso = %s - ((ulong(%s) << 32 | ulong(%s)) - ulong(%s)); uint gsi = uint(gso >> 2);\n", addr, hi, lo, bias);
    if (size < 4 || nw == 1) sp(&c->body, "      if (gso < ulong(gs%d_.w.length()) * 4ul) {\n", k);
    else sp(&c->body, "      if (gso < ulong(gs%d_.w.length()) * 4ul && gsi + %du < uint(gs%d_.w.length())) {\n", k, nw - 1, k);
    if (size < 4) {
        static const char *const sm[] = {"(gs%d_.w[gsi] >> ((uint(gso) & 3u) * 8u)) & 0xFFu", "uint(sx8(gs%d_.w[gsi] >> ((uint(gso) & 3u) * 8u)))",
                                         "(gs%d_.w[gsi] >> ((uint(gso) & 2u) * 8u)) & 0xFFFFu", "uint(sx16(gs%d_.w[gsi] >> ((uint(gso) & 2u) * 8u)))"};
        if (d != RZ) {
            char e[160];
            snprintf(e, sizeof e, sm[size], k);
            c->reg_used[d] = 1;
            sp(&c->body, "        r%d = %s;\n", d, e);
        }
    } else
        for (int j = 0; j < nw; j++)
            if (d != RZ && d + j < RZ) { c->reg_used[d + j] = 1; sp(&c->body, "        r%d = gs%d_.w[gsi + %du];\n", d + j, k, j); }
    sp(&c->body, "      } else {\n");
}

// BRA and EXIT carry a condition-code test (bits 0-4, 15: T) besides their predicate. One that never holds here: F,
// or the CSM / FCSM tests (24-29) that read the vertex-stage vote of VOTE.VTG. Older GLSLC vertex shaders open with
// VOTE.VTG.R + EXIT.FCSM_TR, an optional early out for warps whose primitives are all culled; the shader's body
// follows. Ryujinx (MIT, InstEmitFlowControl.cs Exit / EmitBranch and InstEmitConditionCode.cs GetCondition) doesn't
// take those either.
static bool is_bra_exit(uint64_t w) {
    return (w & 0xfff0000000000020ull) == 0xe240000000000000ull || (w & 0xfff0000000000000ull) == 0xe300000000000000ull;
}
static bool flow_never(uint64_t w) {
    if (!is_bra_exit(w)) return false;
    unsigned cc = (unsigned)(w & 0x1f);
    return cc == 0 || (cc >= 24 && cc <= 29);
}
// A BRA / EXIT whose test reads the flags: it's taken when its predicate and the test hold (cc_cond).
static bool cc_tested(uint64_t w) { return is_bra_exit(w) && (w & 0x1f) != 15 && !flow_never(w); }

// The test as a condition on the zero / sign flags (ccz, ccs), as Ryujinx's GetCondition (MIT) reads N and Z. V (the
// overflow flag) is 0 unless a .CC write that sets it is in the program (vc): then the tests that read it fail, as
// do the ones on C (carry), OFF / OFT and the CSM tests; NULL.
static const char *cc_cond(int t, bool vc) {
    switch (t) {
    case 2: return "(!ccs && ccz)";                     // EQ
    case 5: return "!ccz";                              // NE
    case 7: return "!(ccs && ccz)";                     // NUM
    case 8: return "(ccs && ccz)";                      // NAN
    case 10: return "ccz";                              // EQU
    case 13: return "(ccs || !ccz)";                    // NEU
    case 18: return "!ccs";                             // SFF
    case 21: return "ccs";                              // SFT
    case 30: return "(ccs || ccz)";                     // RLE
    case 31: return "!(ccs || ccz)";                    // RGT
    }
    if (vc) return NULL;
    switch (t) {                                        // V = 0
    case 1: return "(ccs && !ccz)";                     // LT: (N & !Z) ^ V
    case 3: return "(ccs != ccz)";                      // LE: N ^ (Z | V)
    case 4: return "(!ccs && !ccz)";                    // GT: !((N ^ V) | Z)
    case 6: return "!ccs";                              // GE: !(N ^ V)
    case 9: return "ccs";                               // LTU: N ^ V
    case 11: return "(ccs || ccz)";                     // LEU: (N ^ V) | Z
    case 12: return "(!ccs != ccz)";                    // GTU: !N ^ (V | Z)
    case 14: return "(!ccs || ccz)";                    // GEU: (!N | Z) ^ V
    }
    return NULL;
}

// The instructions that write the flags with .CC (bit 47, the 32I forms bit 52), from Ryujinx's instruction table and
// decoders (MIT, Decoders/InstTable.cs, InstDecoders.cs WriteCC). Only programs with a flag test (c->cc_tests) model
// the writes: Z and N from the result, as Ryujinx's SetZnFlags / SetFPZnFlags; a writer that isn't modelled there
// fails the translation by name. CCK_SELF: the handler sets the flags itself (I2I). CCK_SUM: IADD / ISCADD, whose .CC
// form keeps its own carry block (cc_take); with .X (IADD, IADD32I) Z is ANDed with the previous Z (Ryujinx
// SetIaddFlags / SetZnFlags extended). IADD3 doesn't write them there.
enum { CCK_NONE, CCK_INT, CCK_FLOAT, CCK_FSET, CCK_ISET, CCK_SELF, CCK_SUM };
static const struct { uint64_t m, v; uint8_t bit, kind; bool vc; const char *name; } cc_writers[] = {
    {0xfff8000000000000ull, 0x5c00000000000000ull, 47, CCK_NONE, false, "BFE"},
    {0xfff8000000000000ull, 0x4c00000000000000ull, 47, CCK_NONE, false, "BFE"},
    {0xfff8000000000000ull, 0x5bf0000000000000ull, 47, CCK_NONE, false, "BFI"},
    {0xfff8000000000000ull, 0x4bf0000000000000ull, 47, CCK_NONE, false, "BFI"},
    {0xfff8000000000000ull, 0x53f0000000000000ull, 47, CCK_NONE, false, "BFI"},
    {0xfff8000000000000ull, 0x5098000000000000ull, 47, CCK_NONE, false, "CSET"},
    {0xfff8000000000000ull, 0x50a0000000000000ull, 47, CCK_NONE, false, "CSETP"},
    {0xfff8000000000000ull, 0x5c70000000000000ull, 47, CCK_NONE, false, "DADD"},
    {0xfff8000000000000ull, 0x4c70000000000000ull, 47, CCK_NONE, false, "DADD"},
    {0xfff8000000000000ull, 0x5c50000000000000ull, 47, CCK_NONE, false, "DMNMX"},
    {0xfff8000000000000ull, 0x4c50000000000000ull, 47, CCK_NONE, false, "DMNMX"},
    {0xfff8000000000000ull, 0x5c80000000000000ull, 47, CCK_NONE, false, "DMUL"},
    {0xfff8000000000000ull, 0x4c80000000000000ull, 47, CCK_NONE, false, "DMUL"},
    {0xfff8000000000000ull, 0x5ca8000000000000ull, 47, CCK_NONE, false, "F2F"},
    {0xfff8000000000000ull, 0x4ca8000000000000ull, 47, CCK_NONE, false, "F2F"},
    {0xfff8000000000000ull, 0x5cb0000000000000ull, 47, CCK_NONE, false, "F2I"},
    {0xfff8000000000000ull, 0x4cb0000000000000ull, 47, CCK_NONE, false, "F2I"},
    {0xfff8000000000000ull, 0x5c58000000000000ull, 47, CCK_FLOAT, false, "FADD"},
    {0xfff8000000000000ull, 0x4c58000000000000ull, 47, CCK_FLOAT, false, "FADD"},
    {0xfff8000000000000ull, 0x5c30000000000000ull, 47, CCK_NONE, false, "FLO"},
    {0xfff8000000000000ull, 0x4c30000000000000ull, 47, CCK_NONE, false, "FLO"},
    {0xfff8000000000000ull, 0x5c60000000000000ull, 47, CCK_FLOAT, false, "FMNMX"},
    {0xfff8000000000000ull, 0x4c60000000000000ull, 47, CCK_FLOAT, false, "FMNMX"},
    {0xfff8000000000000ull, 0x5c68000000000000ull, 47, CCK_FLOAT, false, "FMUL"},
    {0xfff8000000000000ull, 0x4c68000000000000ull, 47, CCK_FLOAT, false, "FMUL"},
    {0xfff8000000000000ull, 0x50f8000000000000ull, 47, CCK_NONE, false, "FSWZADD"},
    {0xfff8000000000000ull, 0x5cb8000000000000ull, 47, CCK_NONE, false, "I2F"},
    {0xfff8000000000000ull, 0x4cb8000000000000ull, 47, CCK_NONE, false, "I2F"},
    {0xfff8000000000000ull, 0x5ce0000000000000ull, 47, CCK_SELF, false, "I2I"},
    {0xfff8000000000000ull, 0x4ce0000000000000ull, 47, CCK_SELF, false, "I2I"},
    {0xfff8000000000000ull, 0x5c10000000000000ull, 47, CCK_SUM, true, "IADD"},
    {0xfff8000000000000ull, 0x4c10000000000000ull, 47, CCK_SUM, true, "IADD"},
    {0xfff8000000000000ull, 0x5c20000000000000ull, 47, CCK_INT, false, "IMNMX"},
    {0xfff8000000000000ull, 0x4c20000000000000ull, 47, CCK_INT, false, "IMNMX"},
    {0xfff8000000000000ull, 0x5c38000000000000ull, 47, CCK_NONE, false, "IMUL"},
    {0xfff8000000000000ull, 0x4c38000000000000ull, 47, CCK_NONE, false, "IMUL"},
    {0xfff8000000000000ull, 0x5c18000000000000ull, 47, CCK_SUM, true, "ISCADD"},
    {0xfff8000000000000ull, 0x4c18000000000000ull, 47, CCK_SUM, true, "ISCADD"},
    {0xfff8000000000000ull, 0x5bd0000000000000ull, 47, CCK_NONE, false, "LEA"},
    {0xfff8000000000000ull, 0x4bd0000000000000ull, 47, CCK_NONE, false, "LEA"},
    {0xfff8000000000000ull, 0x5bd8000000000000ull, 47, CCK_NONE, false, "LEAHI"},
    {0xfff8000000000000ull, 0x5c40000000000000ull, 47, CCK_INT, false, "LOP"},
    {0xfff8000000000000ull, 0x4c40000000000000ull, 47, CCK_INT, false, "LOP"},
    {0xfff8000000000000ull, 0x5be0000000000000ull, 47, CCK_INT, false, "LOP3"},
    {0xfff8000000000000ull, 0x5088000000000000ull, 47, CCK_NONE, false, "PSET"},
    {0xfff8000000000000ull, 0x5bf8000000000000ull, 47, CCK_NONE, false, "SHF"},
    {0xfff8000000000000ull, 0x5cf8000000000000ull, 47, CCK_NONE, false, "SHF"},
    {0xfff8000000000000ull, 0x5c48000000000000ull, 47, CCK_INT, false, "SHL"},
    {0xfff8000000000000ull, 0x4c48000000000000ull, 47, CCK_INT, false, "SHL"},
    {0xfff8000000000000ull, 0x5c28000000000000ull, 47, CCK_INT, false, "SHR"},
    {0xfff8000000000000ull, 0x4c28000000000000ull, 47, CCK_INT, false, "SHR"},
    {0xfef8000000000000ull, 0x3800000000000000ull, 47, CCK_NONE, false, "BFE"},
    {0xfef8000000000000ull, 0x36f0000000000000ull, 47, CCK_NONE, false, "BFI"},
    {0xfef8000000000000ull, 0x3870000000000000ull, 47, CCK_NONE, false, "DADD"},
    {0xfff0000000000000ull, 0x5b70000000000000ull, 47, CCK_NONE, false, "DFMA"},
    {0xfff0000000000000ull, 0x4b70000000000000ull, 47, CCK_NONE, false, "DFMA"},
    {0xfff0000000000000ull, 0x5370000000000000ull, 47, CCK_NONE, false, "DFMA"},
    {0xfef8000000000000ull, 0x3850000000000000ull, 47, CCK_NONE, false, "DMNMX"},
    {0xfef8000000000000ull, 0x3880000000000000ull, 47, CCK_NONE, false, "DMUL"},
    {0xfef8000000000000ull, 0x38a8000000000000ull, 47, CCK_NONE, false, "F2F"},
    {0xfef8000000000000ull, 0x38b0000000000000ull, 47, CCK_NONE, false, "F2I"},
    {0xfef8000000000000ull, 0x3858000000000000ull, 47, CCK_FLOAT, false, "FADD"},
    {0xfef8000000000000ull, 0x3830000000000000ull, 47, CCK_NONE, false, "FLO"},
    {0xfef8000000000000ull, 0x3860000000000000ull, 47, CCK_FLOAT, false, "FMNMX"},
    {0xfef8000000000000ull, 0x3868000000000000ull, 47, CCK_FLOAT, false, "FMUL"},
    {0xfef8000000000000ull, 0x38b8000000000000ull, 47, CCK_NONE, false, "I2F"},
    {0xfef8000000000000ull, 0x38e0000000000000ull, 47, CCK_SELF, false, "I2I"},
    {0xfef8000000000000ull, 0x3810000000000000ull, 47, CCK_SUM, true, "IADD"},
    {0xfff0000000000000ull, 0x5cc0000000000000ull, 47, CCK_NONE, true, "IADD3"},
    {0xfff0000000000000ull, 0x4cc0000000000000ull, 47, CCK_NONE, true, "IADD3"},
    {0xfef8000000000000ull, 0x3820000000000000ull, 47, CCK_INT, false, "IMNMX"},
    {0xfef8000000000000ull, 0x3838000000000000ull, 47, CCK_NONE, false, "IMUL"},
    {0xfef8000000000000ull, 0x3818000000000000ull, 47, CCK_SUM, true, "ISCADD"},
    {0xfff0000000000000ull, 0x5b50000000000000ull, 47, CCK_ISET, false, "ISET"},
    {0xfff0000000000000ull, 0x4b50000000000000ull, 47, CCK_ISET, false, "ISET"},
    {0xfef8000000000000ull, 0x36d0000000000000ull, 47, CCK_NONE, false, "LEA"},
    {0xfef8000000000000ull, 0x3840000000000000ull, 47, CCK_INT, false, "LOP"},
    {0xfef8000000000000ull, 0x36f8000000000000ull, 47, CCK_NONE, false, "SHF"},
    {0xfef8000000000000ull, 0x38f8000000000000ull, 47, CCK_NONE, false, "SHF"},
    {0xfef8000000000000ull, 0x3848000000000000ull, 47, CCK_INT, false, "SHL"},
    {0xfef8000000000000ull, 0x3828000000000000ull, 47, CCK_INT, false, "SHR"},
    {0xfef0000000000000ull, 0x3670000000000000ull, 47, CCK_NONE, false, "DFMA"},
    {0xfef0000000000000ull, 0x38c0000000000000ull, 47, CCK_NONE, true, "IADD3"},
    {0xfef0000000000000ull, 0x3650000000000000ull, 47, CCK_ISET, false, "ISET"},
    {0xffc0000000000000ull, 0x5b00000000000000ull, 47, CCK_NONE, true, "XMAD"},
    {0xff80000000000000ull, 0x5900000000000000ull, 47, CCK_NONE, false, "DSET"},
    {0xff80000000000000ull, 0x4900000000000000ull, 47, CCK_NONE, false, "DSET"},
    {0xff80000000000000ull, 0x5980000000000000ull, 47, CCK_FLOAT, false, "FFMA"},
    {0xff80000000000000ull, 0x4980000000000000ull, 47, CCK_FLOAT, false, "FFMA"},
    {0xff80000000000000ull, 0x5180000000000000ull, 47, CCK_FLOAT, false, "FFMA"},
    {0xff80000000000000ull, 0x5a00000000000000ull, 47, CCK_NONE, false, "IMAD"},
    {0xff80000000000000ull, 0x4a00000000000000ull, 47, CCK_NONE, false, "IMAD"},
    {0xff80000000000000ull, 0x5200000000000000ull, 47, CCK_NONE, false, "IMAD"},
    {0xff80000000000000ull, 0x5000000000000000ull, 47, CCK_NONE, false, "VABSDIFF4"},
    {0xfec0000000000000ull, 0x3600000000000000ull, 47, CCK_NONE, true, "XMAD"},
    {0xff80000000000000ull, 0x5100000000000000ull, 47, CCK_NONE, true, "XMAD"},
    {0xfe80000000000000ull, 0x3200000000000000ull, 47, CCK_NONE, false, "DSET"},
    {0xfe80000000000000ull, 0x3280000000000000ull, 47, CCK_FLOAT, false, "FFMA"},
    {0xff00000000000000ull, 0x1e00000000000000ull, 52, CCK_FLOAT, false, "FMUL32I"},
    {0xff00000000000000ull, 0x5800000000000000ull, 47, CCK_FSET, false, "FSET"},
    {0xff00000000000000ull, 0x4800000000000000ull, 47, CCK_FSET, false, "FSET"},
    {0xfe80000000000000ull, 0x3400000000000000ull, 47, CCK_NONE, false, "IMAD"},
    {0xff00000000000000ull, 0x1f00000000000000ull, 52, CCK_NONE, false, "IMUL32I"},
    {0xff00000000000000ull, 0x5400000000000000ull, 47, CCK_NONE, false, "VABSDIFF"},
    {0xff00000000000000ull, 0x5f00000000000000ull, 47, CCK_NONE, false, "VMAD"},
    {0xff00000000000000ull, 0x5700000000000000ull, 47, CCK_NONE, false, "VSHL"},
    {0xff00000000000000ull, 0x5600000000000000ull, 47, CCK_NONE, false, "VSHR"},
    {0xfe00000000000000ull, 0x3000000000000000ull, 47, CCK_FSET, false, "FSET"},
    {0xfe00000000000000ull, 0x1c00000000000000ull, 52, CCK_SUM, true, "IADD32I"},
    {0xfe00000000000000ull, 0x0200000000000000ull, 47, CCK_INT, false, "LOP3"},
    {0xfe00000000000000ull, 0x3a00000000000000ull, 47, CCK_NONE, false, "VMNMX"},
    {0xfe00000000000000ull, 0x4000000000000000ull, 47, CCK_NONE, false, "VSET"},
    {0xfe00000000000000ull, 0x4e00000000000000ull, 47, CCK_NONE, true, "XMAD"},
    {0xfc00000000000000ull, 0x0800000000000000ull, 52, CCK_FLOAT, false, "FADD32I"},
    {0xfc00000000000000ull, 0x0c00000000000000ull, 52, CCK_FLOAT, false, "FFMA32I"},
    {0xfc00000000000000ull, 0x1000000000000000ull, 52, CCK_NONE, false, "IMAD32I"},
    {0xfc00000000000000ull, 0x1400000000000000ull, 52, CCK_SUM, true, "ISCADD32I"},
    {0xfc00000000000000ull, 0x1800000000000000ull, 47, CCK_NONE, false, "LEAHI"},
    {0xfc00000000000000ull, 0x3c00000000000000ull, 47, CCK_INT, false, "LOP3"},
    {0xfc00000000000000ull, 0x0400000000000000ull, 52, CCK_INT, false, "LOP32I"},
    {0xfc00000000000000ull, 0x2000000000000000ull, 47, CCK_NONE, false, "VADD"},
};
static int cc_writer(uint64_t w) {  // index into cc_writers of the instruction if it writes the flags, else -1
    for (size_t i = 0; i < sizeof cc_writers / sizeof *cc_writers; i++)
        if ((w & cc_writers[i].m) == cc_writers[i].v) return (w >> cc_writers[i].bit) & 1 ? (int)i : -1;
    return -1;
}

// S2R SR_LANEID (0x00): the invocation's lane in its 32-thread Maxwell warp. On any host subgroup size the warp is the
// invocation's 32-lane slice of its subgroup, gl_SubgroupInvocationID & 31 (Ryujinx, MIT: EmitLoadSubgroupLaneId); a
// 16-lane subgroup (Mali) is a warp whose lanes 16-31 are inactive, a 64 / 128-lane one (RADV, Turnip) two / four warps.
// In a stage without subgroups (shader.h maxwell_subgroup_lane_stages; MSL vertex functions) the invocation is lane 0
// of a warp of its own. GLSL fragment shaders with maxwell_glsl_quad_deriv get the pixel's place in its 2x2 quad
// (glsl_rewrite's `lane`), the lanes their quad shuffles use. NXGLUE_DEBUG_FEATURE=s2r_lane=0: lane 0 everywhere, as before.
// Returns the lane's expression, NULL for lane 0.
static const char *s2r_lane(Ctx *c) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:s2r_lane"); on = !e || atoi(e) != 0; }
    if (!on) return NULL;
    bool sub = c->glsl ? (maxwell_subgroup_lane_stages & (1u << c->stage)) != 0 ||
                             (c->stage == STAGE_FRAGMENT && maxwell_glsl_quad_deriv)
                       : c->stage == STAGE_FRAGMENT || c->stage == STAGE_COMPUTE;
    if (!sub) return NULL;
    c->uses_lane = true;
    return "(lane & 31u)";
}

// S2R SR_EQMASK / LTMASK / LEMASK / GTMASK / GEMASK (0x38-0x3c): the lanes of the 32-lane warp equal to, below, up to,
// above and from this one, active or not, from the lane (s2r_lane) alone. That is this invocation's 32-bit word of
// gl_Subgroup<Eq / Lt / Le / Gt / Ge>Mask (Ryujinx, MIT: EmitLoadSubgroupMask) on every subgroup size, and needs no
// ballot. Lane 0 of a warp of its own where there are no subgroups: Eq 1, Lt 0, Le 1, Gt ~1, Ge ~0.
// NXGLUE_DEBUG_FEATURE=s2r_lanemask=0: 0, as before. sr: 0x38-0x3c; out: the expression.
static void s2r_lanemask(Ctx *c, int sr, char *out) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:s2r_lanemask"); on = !e || atoi(e) != 0; }
    if (!on) { strcpy(out, "0u"); return; }
    static const char *const k0[] = {"1u", "0u", "1u", "0xfffffffeu", "0xffffffffu"};
    const char *l = s2r_lane(c);
    if (!l) { strcpy(out, k0[sr - 0x38]); return; }
    switch (sr) {
    case 0x38: sprintf(out, "(1u << %s)", l); break;
    case 0x39: sprintf(out, "((1u << %s) - 1u)", l); break;
    case 0x3a: sprintf(out, "((2u << %s) - 1u)", l); break;  // (lane 31: 2u << 31 is 0, the mask ~0)
    case 0x3b: sprintf(out, "(~((2u << %s) - 1u))", l); break;
    default: sprintf(out, "(~((1u << %s) - 1u))", l); break;
    }
}

// S2R SR_THREAD_KILL (0x13): nonzero for an invocation that only runs for its quad's derivatives - a helper
// invocation (NAK, MIT: load_helper_invocation reads it). GLSLC's fragment RED / ATOM code tests it so that helpers
// neither vote nor add. Fragment shaders: gl_HelperInvocation (Vulkan 1.0's HelperInvocation built-in; MSL
// simd_is_helper_thread()); other stages have no helpers: 0 (Ryujinx, MIT: InstEmitMove S2r, the same split).
// NXGLUE_DEBUG_FEATURE=s2r_thread_kill=0: 0, as before.
static const char *s2r_thread_kill(Ctx *c) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:s2r_thread_kill"); on = !e || atoi(e) != 0; }
    if (!on || c->stage != STAGE_FRAGMENT) return "0u";
    return c->glsl ? "(gl_HelperInvocation ? 1u : 0u)" : "(simd_is_helper_thread() ? 1u : 0u)";
}

// SHFL (IDX / UP / DOWN / BFLY) with Maxwell's semantics: b is the lane, offset or xor mask (its low 5 bits), c packs
// the clamp (bits 0-4) and the segment mask (bits 8-12). The segment mask keeps the lane's own bits in the source
// lane, the clamp bounds it; out of bounds (the predicate false) the invocation keeps its own value. nvx_shfl and
// nvx_shfl_ok (shader.h MAXWELL_SHFL_FN, the same text in GLSL, MSL and the C unit test) give the host source lane and
// the predicate. The warp is the invocation's 32-lane slice of its host subgroup, as for S2R SR_LANEID (s2r_lane): on a
// 64 / 128-lane subgroup (RADV, Turnip) the source is in the invocation's own slice; on a 16 / 8-lane one (Mali) a
// source lane past gl_SubgroupSize (an inactive lane on Maxwell: undefined there) reads the invocation's own value and
// the predicate stays Maxwell's in-bounds test. A stage without subgroup shuffles (shader.h
// maxwell_subgroup_shuffle_stages; MSL vertex functions) is lane 0 of a warp of its own. Design reference: Ryujinx
// (MIT), HelperFunctionManager GenerateShuffle* / GenerateSubgroupShuffleIndex; UP bounds j by the c-derived limit as
// PTX shfl does (Ryujinx uses the segment start: the same for the clamp 0 that compilers emit for UP).
// BFLY with immediate b and c that no lane takes out of bounds is a plain subgroup xor (most SHFLs: the quad swaps).
// NXGLUE_DEBUG_FEATURE=shfl_segment=0: the old absolute-lane subgroup shuffles with the predicate always true. Fragment shaders
// with maxwell_glsl_quad_deriv keep the quad swaps (the caller). Returns false when the caller emits the old form.
// (GLSL, fragment) a quad xor of lane mask 1 / 2 / 3 as the quad operation subgroupQuadSwapHorizontal / Vertical /
// Diagonal: GL_KHR_shader_subgroup_quad defines the quad swaps over the whole 2x2 quad, helper invocations included,
// while a fragment subgroupShuffleXor may leave helpers out (the spec allows it; RADV on RDNA4 does), so the lanes on a
// triangle's edge would read undefined values. The quad's lanes 0-3 are its pixels in Maxwell's order (bit 0 x, bit 1
// y), the order subgroupShuffleXor already relied on. Only where the device lists quad operations for the fragment
// stage (shader.h maxwell_subgroup_quad_stages) and the quad swaps don't go through derivatives
// (maxwell_glsl_quad_deriv). The upstream fix this follows: LAS Recomp #925 (MIT), re-implemented from its description.
// GFXHOST_QUAD_SWAP=0: the subgroupShuffleXor text, as before. Returns the function, NULL for the old form.
static const char *quad_swap_fn(Ctx *c, unsigned b) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("GFXHOST_QUAD_SWAP"); on = !(e && *e) || atoi(e) != 0; }
    static const char *const fn[] = {NULL, "subgroupQuadSwapHorizontal", "subgroupQuadSwapVertical", "subgroupQuadSwapDiagonal"};
    if (!on || !c->glsl || c->stage != STAGE_FRAGMENT || maxwell_glsl_quad_deriv || b < 1 || b > 3 ||
        !(maxwell_subgroup_quad_stages & (1u << STAGE_FRAGMENT)))
        return NULL;
    c->quad_swap_used = true;
    return fn[b];
}

static const char maxwell_shfl_fn[] = MAXWELL_STR(MAXWELL_SHFL_FN);  // (the prelude helper: shader.h)
static const char maxwell_f16rtz_glsl[] = MAXWELL_STR(MAXWELL_F16RTZ_FN) "\n";  // (rt_kind 4: shader.h)
static bool shfl_segment(Ctx *c, uint64_t w, int d, int a, const char *bv, int pd) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:shfl_segment"); on = !e || atoi(e) != 0; }
    if (!on) return false;
    if (c->glsl && c->stage == STAGE_FRAGMENT && maxwell_glsl_quad_deriv) return false;
    bool sub = c->glsl ? (maxwell_subgroup_shuffle_stages & (1u << c->stage)) != 0
                       : c->stage == STAGE_FRAGMENT || c->stage == STAGE_COMPUTE;
    char cb[32], t[256];
    const char *cv = bits(w, 29, 1) ? (sprintf(cb, "0x%xu", (unsigned)bits(w, 34, 13)), cb) : R((int)bits(w, 39, 8));
    if (bits(w, 30, 2) == 3 && bits(w, 28, 1) && bits(w, 29, 1)) {
        // BFLY with immediate b and c that stays in bounds for every lane (the quad swaps, c 0x1c03; whole-warp
        // reductions, c 0x1f): a subgroup xor, the predicate true. b < 4: the old text (host subgroups have at least 4
        // lanes); b >= 4: the invocation's own value where the subgroup is narrower than b + 1 (Maxwell: an inactive
        // source lane). The subgroup xor stays in the 32-lane slice (b < 32).
        unsigned bi = (unsigned)bits(w, 20, 5), ci = (unsigned)bits(w, 34, 13), g = (ci >> 8) & 31u;
        bool in = true;
        for (unsigned l = 0; l < 32; l++) in = in && (l ^ bi) <= ((l & g) | (ci & 31u & ~g));
        if (in) {
            if (!sub) set_reg(c, d, R(a));
            else if (bi < 4) {
                const char *q = quad_swap_fn(c, bi);
                if (q) sprintf(t, "%s(%s)", q, R(a));
                else sprintf(t, c->glsl ? "subgroupShuffleXor(%s, uint(%s))" : "quad_shuffle_xor(%s, ushort(%s))", R(a), bv);
                set_reg(c, d, t);
            } else {
                if (c->glsl) sprintf(t, "(gl_SubgroupSize > %uu ? subgroupShuffleXor(%s, %uu) : %s)", bi, R(a), bi, R(a));
                else sprintf(t, "simd_shuffle_xor(%s, ushort(%uu))", R(a), bi);
                set_reg(c, d, t);
            }
            if (pd != PT) { c->pred_used[pd] = 1; sp(&c->body, "    p%d = true;\n", pd); }
            return true;
        }
    }
    if (!sub && pd == PT) { set_reg(c, d, R(a)); return true; }  // (lane 0 of a one-lane warp reads itself)
    c->shfl_used = true;
    if (sub) c->uses_lane = true;
    // the predicate first (d may be b's or c's register); then the value, from the host lane nvx_shfl gives
    sp(&c->body, "    {\n");
    if (pd != PT) sp(&c->body, "    uint shp = nvx_shfl_ok(%uu, %s, %s, %s);\n", (unsigned)bits(w, 30, 2), sub ? "(lane & 31u)" : "0u", bv, cv);
    if (sub) {  // (MSL: Apple SIMD-groups are 32 wide)
        sprintf(t, c->glsl ? "subgroupShuffle(%s, nvx_shfl(%uu, lane, %s, %s, gl_SubgroupSize))"
                           : "simd_shuffle(%s, ushort(nvx_shfl(%uu, lane, %s, %s, 32u)))", R(a), (unsigned)bits(w, 30, 2), bv, cv);
        set_reg(c, d, t);
    } else set_reg(c, d, R(a));
    if (pd != PT) { c->pred_used[pd] = 1; sp(&c->body, "    p%d = shp != 0u;\n", pd); }
    sp(&c->body, "    }\n");
    return true;
}

// VMNMX: video min / max with an optional second operation on C. Fields as Ryujinx's InstVmnmx (MIT): D 0-7,
// A 8-15, register B 20-27 (bit 50) or a 16-bit immediate at 20-35, C 39-46; A select 36-38 + sign 48, B select 28-30
// + sign 49 (U8 B0-B3, U16 H0-H1, U32; sign: S8 / S16 / S32); second op 51-53 (MRG_16H, MRG_16L, MRG_8B0, MRG_8B2,
// ACC, MIN, MAX; 7 none), D signed 54, SAT 55, MX 56 (max, else min). The operands are compared as the integers their
// selects make. One signed and one unsigned operand are compared exactly (Ryujinx folds that case into one 32-bit
// compare); the result is the winner. SAT clamps a winner above INT32_MAX to INT32_MAX for a signed D, and a negative
// winner to 0 for an unsigned D. The second op works on that result and C: MIN / MAX signed if D is signed, ACC
// adds, MRG puts the result's low 16 / 8 bits into C's half / byte. The .CC form's flags are not made (a later
// branch on them fails the translation: cc_writers).
static void vsel_expr(char *out, const char *r, int sel) {
    int k = sel & 7;
    if (k <= 3) sprintf(out, (sel & 8) ? "uint(int(%s << %du) >> 24)" : "((%s >> %du) & 0xffu)", r, (sel & 8) ? 24 - 8 * k : 8 * k);
    else if (k <= 5) sprintf(out, (sel & 8) ? "uint(int(%s << %du) >> 16)" : "((%s >> %du) & 0xffffu)", r, (sel & 8) ? 16 - 16 * (k - 4) : 16 * (k - 4));
    else sprintf(out, "%s", r);
}
static void emit_vmnmx(Ctx *c, uint64_t w, int d, int a) {
    int asel = (int)bits(w, 36, 3) | (int)bits(w, 48, 1) << 3, bsel = (int)bits(w, 28, 3) | (int)bits(w, 49, 1) << 3;
    bool bvid = bits(w, 50, 1), dsgn = bits(w, 54, 1), sat = bits(w, 55, 1), mx = bits(w, 56, 1);
    int vop = (int)bits(w, 51, 3);
    bool sa = asel & 8, sb = bsel & 8;
    char xa[96], xb[96];
    vsel_expr(xa, R(a), asel);
    if (bvid) vsel_expr(xb, R((int)bits(w, 20, 8)), bsel);
    else {
        uint32_t imm = (uint32_t)bits(w, 20, 16);
        if (sb) imm = (uint32_t)(int32_t)(int16_t)imm;
        sprintf(xb, "%uu", imm);
        bsel = sb ? 14 : 6;  // (the immediate is a whole 32-bit operand)
    }
    sp(&c->body, "    { uint va = %s, vb = %s, vc = %s, vr; bool vs;\n", xa, xb, R((int)bits(w, 39, 8)));
    if (sa != sb) {  // (exact: the signed one is below the unsigned one if negative or below it as unsigned)
        const char *sv = sa ? "va" : "vb", *uv = sa ? "vb" : "va";
        sp(&c->body, "      bool vl = int(%s) < 0 || %s < %s;\n", sv, sv, uv);
        if (mx) sp(&c->body, "      vr = vl ? %s : %s; vs = !vl;\n", uv, sv);
        else sp(&c->body, "      vr = vl ? %s : %s; vs = vl;\n", sv, uv);
    } else if (sa) {
        sp(&c->body, "      vr = uint(%s(int(va), int(vb))); vs = true;\n", mx ? "max" : "min");
    } else {
        sp(&c->body, "      vr = %s(va, vb); vs = false;\n", mx ? "max" : "min");
    }
    if (sat && dsgn) sp(&c->body, "      if (!vs && vr > 0x7fffffffu) vr = 0x7fffffffu;\n");
    else if (sat) sp(&c->body, "      if (vs && int(vr) < 0) vr = 0u;\n");
    static const char *const second[8] = {"(vc & 0xffffu) | (vr << 16)", "(vc & 0xffff0000u) | (vr & 0xffffu)",
                                          "(vc & 0xffffff00u) | (vr & 0xffu)", "(vc & 0xff00ffffu) | ((vr & 0xffu) << 16)",
                                          "vr + vc", NULL, NULL, "vr"};
    char e[160];
    if (vop == 5 || vop == 6) sprintf(e, dsgn ? "uint(%s(int(vr), int(vc)))" : "%s(vr, vc)", vop == 5 ? "min" : "max");
    else sprintf(e, "%s", second[vop]);
    sp(&c->body, "      vr = %s;\n", e);
    set_reg(c, d, "vr");
    sp(&c->body, "    }\n");
}

static void emit_insn_one(Ctx *c, uint64_t w, uint32_t pc) {
    char t[2048], u[2048];
    c->xpc = pc;
    int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8);
    int pr = (int)bits(w, 16, 3);
    bool prn = bits(w, 19, 1);
    uint16_t op13 = (uint16_t)(w >> 51);  // top 13 bits
    // predicate guard. SSY/PBK/PCNT/PRET take no predicate: those bits are zero in the encoding,
    // which would otherwise read as @P0.
    uint64_t top12 = w & 0xfff0000000000000ull;
    if (top12 == 0xe290000000000000ull || top12 == 0xe2a0000000000000ull || top12 == 0xe2b0000000000000ull ||
        top12 == 0xe270000000000000ull) {
        pr = PT;
        prn = false;
    }
    bool guarded = !(pr == PT && !prn);
    if ((pr == PT && prn) || flow_never(w)) return;  // @!pt: never executes
    if (guarded) sp(&c->body, "  if (%s) {\n", P(pr, prn));
    int ccw = c->cc_tests ? cc_writer(w) : -1;  // a .CC write in a program that branches on the flags
    c->cc_capture = c->cc_captured = c->cc_ext = false;
    if (ccw >= 0 && cc_writers[ccw].kind == CCK_NONE) fail(c, "branch on the flags after %s.CC", cc_writers[ccw].name);
    else if (ccw >= 0 && cc_writers[ccw].kind != CCK_SELF) c->cc_capture = true;
    const char *cct = c->cc_tests && cc_tested(w) ? cc_cond((int)(w & 0x1f), c->cc_vc) : NULL;  // (cc_tests: checked)
    if (cct) c->uses_cc = true;  // (the flags as they start, 0, when no .CC write came before)

#define OPM(val, mask) ((w & (uint64_t)(mask)) == (uint64_t)(val))
    if (OPM(0xe300000000000000ull, 0xfff0000000000000ull)) {  // EXIT
        if (cct) sp(&c->body, "    if (%s) {\n", cct);
        sp(&c->body, c->branchy ? "    exit_now = true; break;\n" : "    break;\n");
        if (cct) sp(&c->body, "    }\n");
    } else if (OPM(0xe330000000000000ull, 0xfff0000000000000ull)) {  // KIL
        c->info->uses_discard = true;
        if (gfxhost__env_on("NXGLUE_DEBUG_TEST:no_discard", 0)) {
        } else if (!c->glsl) sp(&c->body, "    discard_fragment();\n");
        else if (c->stage == STAGE_FRAGMENT) sp(&c->body, "    discard;\n");
        else sp(&c->body, "    /* kil */\n");  // GLSL has discard in fragment shaders only
    } else if (OPM(0xe240000000000000ull, 0xfff0000000000020ull)) {  // BRA
        uint32_t target = norm_target((int64_t)pc + 8 + sbits(w, 20, 24));
        c->uses_branches = true;
        if (cct) sp(&c->body, "    if (%s) { pc = %uu; continue; }\n", cct, target);
        else sp(&c->body, "    pc = %uu; continue;\n", target);
    } else if (OPM(0xe290000000000000ull, 0xfff0000000000020ull)) {  // SSY
        c->uses_branches = true;
        stack_push(c, "ssy", norm_target((int64_t)pc + 8 + sbits(w, 20, 24)));
    } else if (OPM(0xe2a0000000000000ull, 0xfff0000000000020ull)) {  // PBK
        c->uses_branches = true;
        stack_push(c, "pbk", norm_target((int64_t)pc + 8 + sbits(w, 20, 24)));
    } else if (OPM(0xe2b0000000000000ull, 0xfff0000000000020ull)) {  // PCNT
        c->uses_branches = true;
        stack_push(c, "pcnt", norm_target((int64_t)pc + 8 + sbits(w, 20, 24)));
    } else if (OPM(0xf0f8000000000000ull, 0xfff8000000000000ull)) {  // SYNC
        stack_pop(c, "ssy", false, pc);
    } else if (OPM(0xe340000000000000ull, 0xfff0000000000000ull)) {  // BRK
        stack_pop(c, "pbk", false, pc);
    } else if (OPM(0xe350000000000000ull, 0xfff0000000000000ull)) {  // CONT
        stack_pop(c, "pcnt", true, pc);
    } else if (OPM(0xf0f0000000000000ull, 0xfff8000000000000ull) || OPM(0x50b0000000000000ull, 0xfff8000000000000ull) ||
               OPM(0xef98000000000000ull, 0xfff8000000000000ull)) {
        // DEPBAR / NOP / MEMBAR
    } else if (OPM(0xe00000000000ff00ull, 0xff0000400000ff00ull) || OPM(0xe000004000000000ull, 0xff00004000000000ull)) {
        // IPA: interpolate fragment input
        bool idx = bits(w, 38, 1);
        uint32_t addr = (uint32_t)bits(w, 28, 10);
        int mode = (int)bits(w, 54, 2);  // 0 pass, 1 multiply, 2 constant, 3 sc
        if (!idx && addr >= 0x80 && addr < 0x280) {
            int at = (addr - 0x80) >> 4;
            if (mode == 2) c->flat_mask |= 1u << at;
            if (mode != 2 || bits(w, 51, 1)) c->ipa_nonflat_mask |= 1u << at;
        }
        c->ipa_mode = mode;
        c->ipa_mul = (int)bits(w, 20, 8);
        if (idx) attr_load_indexed(c, d, (int)bits(w, 8, 8));  // (the address is Ra; imm10 is not used)
        else attr_load(c, d, addr, NULL);
        c->ipa_mode = -1;
        if (bits(w, 51, 1) && d != RZ) sp(&c->body, "    r%d = as_type<uint>(saturate(as_type<float>(r%d)));\n", d, d);
    } else if (OPM(0xefd8000000000000ull, 0xfff8000000000000ull)) {  // LD attribute
        int n = 1 + (int)bits(w, 47, 2);
        uint32_t addr = (uint32_t)bits(w, 20, 10);
        int ia = (int)bits(w, 8, 8);
        bool p_ = bits(w, 31, 1), o_ = bits(w, 32, 1);
        if (ia != RZ && addr == 0 && !p_ && !o_) {  // physical: the address is Ra (+4 per further register)
            for (int i = 0; i < n; i++) {
                if (i == 0) attr_load_indexed(c, d, ia);
                else fail(c, "indexed ld a[] of %d registers", n);
            }
        } else {
            if (ia != RZ) { fail(c, "indexed ld a[]"); }
            for (int i = 0; i < n; i++) attr_load(c, d + i, addr + 4 * i, NULL);
        }
    } else if (OPM(0xefa0000000000000ull, 0xfff8000000000000ull)) {  // AL2P Rd = Ra + imm11 (an attribute address)
        int ra = (int)bits(w, 8, 8);
        uint32_t imm = (uint32_t)bits(w, 20, 11);
        char b[16], e[64];
        // (bits 44:3, a predicate destination in Ryujinx InstAl2p, are ignored there too)
        sprintf(e, "(%s + %#xu)", ra == RZ ? "0u" : reg(c, ra, b), imm);
        set_reg(c, d, e);
        if (d != RZ && ra == RZ) c->al2p_imm[d] = 0;  // (a constant address: not an AL2P base)
        else if (d != RZ) c->al2p_imm[d] = (int16_t)(imm + 1);
    } else if (OPM(0xeff0000000000000ull, 0xfff8000000000000ull)) {  // ST attribute
        int n = 1 + (int)bits(w, 47, 2);
        uint32_t addr = (uint32_t)bits(w, 20, 10);
        for (int i = 0; i < n; i++) attr_store(c, d + i, addr + 4 * i);
    } else if (OPM(0xef90000000000000ull, 0xfff8000000000000ull)) {  // LD c[idx][reg + imm]
        int idx = (int)bits(w, 36, 5);
        // signed 16-bit (Ryujinx InstEmitMemory.Ldc: Imm16ToSInt(op.CbufOffset)): compilers hoist a row base into the
        // register and reach the rows before it with a negative offset (Wonder's instance matrices: c[8][R16 - 0x10])
        int64_t off = (int64_t)(int16_t)bits(w, 20, 16);
        int sz = (int)bits(w, 48, 3);
        int n = sz == 5 ? 2 : 1;
        char rb[16];
        const char *dyn = a == RZ ? NULL : reg(c, a, rb);
        // LDC.64 R4, c[i][R4 + x]: the address register is also a destination. Read it once before the writes, or
        // the second word comes from c[i][<first word> + x + 4] (fix from letsgo-recomp)
        bool overlap = dyn && n > 1 && a >= d && a < d + n;
        if (overlap) { sp(&c->body, "    { uint ldc_addr = %s;\n", dyn); dyn = "ldc_addr"; }
        for (int i = 0; i < n; i++) {
            char cb[256];
            cbuf_ref(c, idx, off + 4 * i, dyn, cb);
            if (dyn) c->info->cbuf_size[idx] = 0x10000;
            set_reg(c, d + i, cb);
        }
        if (overlap) sp(&c->body, "    }\n");
    } else if (OPM(0xd000000000000000ull, 0xf600000000000000ull)) {  // TEXS
        emit_texs(c, w, false);
    } else if (OPM(0xd200000000000000ull, 0xf600000000000000ull)) {  // TLDS
        emit_texs(c, w, true);
    } else if (OPM(0xc038000000000000ull, 0xfc38000000000000ull)) {  // TEX
        emit_tex(c, w, false);
    } else if (OPM(0xde00000000000000ull, 0xffc0000000000000ull)) {  // TXD
        emit_txd(c, w);
    } else if (OPM(0xdeb8000000000000ull, 0xfff8000000000000ull)) {  // TEX.B (bindless)
        emit_tex(c, w, true);
    } else if (OPM(0xdc00000000000000ull, 0xff00000000000000ull)) {  // TLD
        emit_tld(c, w, false);
    } else if (OPM(0xdd00000000000000ull, 0xff00000000000000ull)) {  // TLD.B (bindless)
        emit_tld(c, w, true);
    } else if (OPM(0xc800000000000000ull, 0xfc00000000000000ull)) {  // TLD4
        emit_tld4(c, w, false);
    } else if (OPM(0xdec0000000000000ull, 0xffc0010000000000ull)) {  // TLD4.B (bindless)
        emit_tld4(c, w, true);
    } else if (OPM(0xdf00000000000000ull, 0xff40000000000000ull)) {  // TLD4S (bit 55: .F16)
        emit_tld4s(c, w);
    } else if (OPM(0xdf58000000000000ull, 0xfff8000000000000ull)) {  // TMML
        emit_tmml(c, w, false);
    } else if (OPM(0xdf60000000000000ull, 0xfff8000000000000ull)) {  // TMML.B (bindless)
        emit_tmml(c, w, true);
    } else if (OPM(0xdf48000000000000ull, 0xfff8000000000000ull) || OPM(0xdf50000000000000ull, 0xfff8000000000000ull)) {  // TXQ, TXQ.B
        // TXQ.B: the handle is the first register at gpr8, the level the next (Ryujinx EmitTxq: Ra() twice)
        bool txqb = OPM(0xdf50000000000000ull, 0xfff8000000000000ull);
        uint32_t index = txqb ? 0 : (uint32_t)bits(w, 36, 13);
        int qt = (int)bits(w, 22, 6);
        uint32_t mask = (uint32_t)bits(w, 31, 4);
        // (TXQ.B with no result: nothing to do, the handle not looked for. No early return here: emit_insn closes the
        // predicate guard after the switch)
        int slot = txqb && d == RZ ? -1 : txqb ? bindless_slot(c, "txq", a, -1, false, false, false)
                                               : tex_slot(c, index, -1, false, false);  // the type comes from a sample, if any
        if (txqb) a = a == RZ ? RZ : a + 1;
        if (slot >= 0) c->tex_queried[slot] = true;
        if (slot < 0) {
            // (failed by name, or TXQ.B to RZ)
        } else if (qt == 1 && c->glsl) {  // tsize<slot>() is emitted with the slot's final type
            if (c->stage != STAGE_VERTEX) {
                c->uses_rscale = true;
                sp(&c->body, "    { uint lv = %s; uvec4 q = uvec4(uint(floor(float(tsize%d(int(lv)).x) * rscale[%d].z / rscale[%d].x + 0.5f)), "
                   "uint(floor(float(tsize%d(int(lv)).y) * rscale[%d].w / rscale[%d].y + 0.5f)), 1u, uint(textureQueryLevels(t%d)));\n",
                   R(a), slot, slot + 1, slot + 1, slot, slot + 1, slot + 1, slot);
            } else {
                sp(&c->body, "    { uint lv = %s; uvec4 q = uvec4(uint(tsize%d(int(lv)).x), uint(tsize%d(int(lv)).y), 1u, uint(textureQueryLevels(t%d)));\n",
                   R(a), slot, slot, slot);
            }
            int n = 0;
            for (int i = 0; i < 4; i++)
                if (mask & (1u << i)) { c->reg_used[d + n] = 1; sp(&c->body, "      r%d = q[%d];\n", d + n, i); n++; }
            sp(&c->body, "    }\n");
        } else if (qt == 1) {  // dimension
            if (c->stage != STAGE_VERTEX) {  // report the guest size of scaled allocations
                c->uses_rscale = true;
                sp(&c->body, "    { uint lv = %s; uint4 q = uint4(uint(round(float(t%d.get_width(lv)) * rscale[%d].z / rscale[%d].x)), "
                   "uint(round(float(t%d.get_height(lv)) * rscale[%d].w / rscale[%d].y)), 1, t%d.get_num_mip_levels());\n",
                   R(a), slot, slot + 1, slot + 1, slot, slot + 1, slot + 1, slot);
            } else {
                sp(&c->body, "    { uint lv = %s; uint4 q = uint4(t%d.get_width(lv), t%d.get_height(lv), 1, t%d.get_num_mip_levels());\n",
                   R(a), slot, slot, slot);
            }
            int n = 0;
            for (int i = 0; i < 4; i++)
                if (mask & (1u << i)) { c->reg_used[d + n] = 1; sp(&c->body, "      r%d = q[%d];\n", d + n, i); n++; }
            sp(&c->body, "    }\n");
        } else {
            fail(c, "txq type %d", qt);
        }
    } else if (OPM(0x5080000000000000ull, 0xfff8000000000000ull)) {  // MUFU
        int fn = (int)bits(w, 20, 4);
        const char *x = NA(F(R(a)), bits(w, 48, 1), bits(w, 46, 1));
        switch (fn) {
        case 0: sprintf(t, "cos(%s)", x); break;
        case 1: sprintf(t, "sin(%s)", x); break;
        case 2: sprintf(t, "exp2(%s)", x); break;
        case 3: sprintf(t, "log2(%s)", x); break;
        case 4: sprintf(t, "(1.0f / %s)", x); break;
        case 5: sprintf(t, "rsqrt(%s)", x); break;
        case 8: sprintf(t, "sqrt(%s)", x); break;
        default: fail(c, "mufu %d", fn); return;
        }
        set_reg(c, d, FRES(t, bits(w, 50, 1)));
    } else if (OPM(0x5c90000000000000ull, 0xfff8000000000000ull) || OPM(0x4c90000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3890000000000000ull, 0xfef8000000000000ull)) {  // RRO: range reduction (no-op for us)
        const char *x = NA(F(B(true)), bits(w, 45, 1), bits(w, 49, 1));
        set_reg(c, d, FRES(x, false));
    } else if (OPM(0x5c58000000000000ull, 0xfff8000000000000ull) || OPM(0x4c58000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3858000000000000ull, 0xfef8000000000000ull)) {  // FADD
        sprintf(t, "(%s + %s)", NA(F(R(a)), bits(w, 48, 1), bits(w, 46, 1)), NA(F(B(true)), bits(w, 45, 1), bits(w, 49, 1)));
        set_reg(c, d, FRES(t, bits(w, 50, 1)));
    } else if (OPM(0x0800000000000000ull, 0xfc00000000000000ull)) {  // FADD32I
        sprintf(u, "as_type<float>(0x%08xu)", (uint32_t)bits(w, 20, 32));
        sprintf(t, "(%s + %s)", NA(F(R(a)), bits(w, 56, 1), bits(w, 54, 1)), NA(u, bits(w, 53, 1), bits(w, 57, 1)));
        set_reg(c, d, FRES(t, false));
    } else if (OPM(0x5c68000000000000ull, 0xfff8000000000000ull) || OPM(0x4c68000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3868000000000000ull, 0xfef8000000000000ull)) {  // FMUL
        static const char *const scale[] = {"", " * 0.5f", " * 0.25f", " * 0.125f", " * 8.0f", " * 4.0f", " * 2.0f", ""};
        sprintf(t, "(%s * %s%s)", F(R(a)), NA(F(B(true)), bits(w, 48, 1), false), scale[bits(w, 41, 3)]);
        set_reg(c, d, FRES(t, bits(w, 50, 1)));
    } else if (OPM(0x1e00000000000000ull, 0xff00000000000000ull)) {  // FMUL32I
        sprintf(t, "(%s * as_type<float>(0x%08xu))", F(R(a)), (uint32_t)bits(w, 20, 32));
        set_reg(c, d, FRES(t, bits(w, 55, 1)));
    } else if (OPM(0x5980000000000000ull, 0xff80000000000000ull) || OPM(0x4980000000000000ull, 0xff80000000000000ull) ||
               OPM(0x5180000000000000ull, 0xff80000000000000ull) || OPM(0x3280000000000000ull, 0xfe80000000000000ull)) {  // FFMA
        const char *bv;
        char cbuf_c[256], bbuf[256];
        const char *cv = operand_c_for_ffma(c, w, cbuf_c, &bv, bbuf);
        sprintf(t, "fma(%s, %s, %s)", F(R(a)), NA(F(bv), bits(w, 48, 1), false), NA(F(cv), bits(w, 49, 1), false));
        set_reg(c, d, FRES(t, bits(w, 50, 1)));
    } else if (OPM(0x0c00000000000000ull, 0xfc00000000000000ull)) {  // FFMA32I
        sprintf(u, "as_type<float>(0x%08xu)", (uint32_t)bits(w, 20, 32));
        sprintf(t, "fma(%s, %s, %s)", NA(F(R(a)), bits(w, 56, 1), false), u, NA(F(R(d)), bits(w, 57, 1), false));
        set_reg(c, d, FRES(t, bits(w, 55, 1)));
    } else if (OPM(0x5c60000000000000ull, 0xfff8000000000000ull) || OPM(0x4c60000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3860000000000000ull, 0xfef8000000000000ull)) {  // FMNMX
        const char *x = NA(F(R(a)), bits(w, 48, 1), bits(w, 46, 1)), *y = NA(F(B(true)), bits(w, 45, 1), bits(w, 49, 1));
        sprintf(t, "(%s ? fmin(%s, %s) : fmax(%s, %s))", P((int)bits(w, 39, 3), bits(w, 42, 1)), x, y, x, y);
        set_reg(c, d, FRES(t, false));
    } else if (OPM(0x5bb0000000000000ull, 0xfff0000000000000ull) || OPM(0x4bb0000000000000ull, 0xfff0000000000000ull) ||
               OPM(0x36b0000000000000ull, 0xfef0000000000000ull)) {  // FSETP
        const char *x = NA(F(R(a)), bits(w, 43, 1), bits(w, 7, 1)), *y = NA(F(B(true)), bits(w, 6, 1), bits(w, 44, 1));
        char cmp[512];
        fcmp_expr(cmp, (int)bits(w, 48, 4), x, y);
        int p = (int)bits(w, 3, 3), q = (int)bits(w, 0, 3), bo = (int)bits(w, 45, 2);
        const char *pc_ = P((int)bits(w, 39, 3), bits(w, 42, 1));
        if (p != PT) { c->pred_used[p] = 1; sp(&c->body, "    { bool cmp = %s; bool pp = %s;\n      p%d = cmp %s pp;\n", cmp, pc_, p, bool_op(bo)); }
        else sp(&c->body, "    { bool cmp = %s; bool pp = %s;\n", cmp, pc_);
        if (q != PT) { c->pred_used[q] = 1; sp(&c->body, "      p%d = !cmp %s pp;\n", q, bool_op(bo)); }
        sp(&c->body, "    }\n");
    } else if (OPM(0x5800000000000000ull, 0xff00000000000000ull) || OPM(0x4800000000000000ull, 0xfe00000000000000ull) ||
               OPM(0x3000000000000000ull, 0xfe00000000000000ull)) {  // FSET
        const char *x = NA(F(R(a)), bits(w, 43, 1), bits(w, 54, 1)), *y = NA(F(B(true)), bits(w, 53, 1), bits(w, 44, 1));
        char cmp[512];
        fcmp_expr(cmp, (int)bits(w, 48, 4), x, y);
        sprintf(t, "((%s) %s %s)", cmp, bool_op((int)bits(w, 45, 2)), P((int)bits(w, 39, 3), bits(w, 42, 1)));
        sprintf(u, bits(w, 52, 1) ? "(%s ? 0x3f800000u : 0u)" : "(%s ? 0xFFFFFFFFu : 0u)", t);
        set_reg(c, d, u);
    } else if (OPM(0x5ba0000000000000ull, 0xfff0000000000000ull) || OPM(0x4ba0000000000000ull, 0xfff0000000000000ull) ||
               OPM(0x36a0000000000000ull, 0xfef0000000000000ull) || OPM(0x53a0000000000000ull, 0xfff0000000000000ull)) {  // FCMP
        char cmp[512], cb[256], bb[256];
        const char *bv, *cv;
        if (OPM(0x53a0000000000000ull, 0xfff0000000000000ull)) {
            bv = R((int)bits(w, 39, 8));
            cv = cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, cb);
        } else {
            bv = operand_b(c, w, true, bb);
            cv = R((int)bits(w, 39, 8));
        }
        fcmp_expr(cmp, (int)bits(w, 48, 4), F(cv), "0.0f");
        sprintf(t, "(%s ? %s : %s)", cmp, R(a), bv);
        set_reg(c, d, t);
    } else if (OPM(0x5c98000000000000ull, 0xfff8000000000000ull) || OPM(0x4c98000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3898000000000000ull, 0xfef8000000000000ull)) {  // MOV
        set_reg(c, d, B(false));
    } else if (OPM(0x0100000000000000ull, 0xfff0000000000000ull)) {  // MOV32I
        sprintf(t, "0x%08xu", (uint32_t)bits(w, 20, 32));
        set_reg(c, d, t);
    } else if (OPM(0x5ca0000000000000ull, 0xfff8000000000000ull) || OPM(0x4ca0000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x38a0000000000000ull, 0xfef8000000000000ull)) {  // SEL
        sprintf(t, "(%s ? %s : %s)", P((int)bits(w, 39, 3), bits(w, 42, 1)), R(a), B(false));
        set_reg(c, d, t);
    } else if (OPM(0x5cb0000000000000ull, 0xfff8000000000000ull) || OPM(0x4cb0000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x38b0000000000000ull, 0xfef8000000000000ull)) {  // F2I (src fmt bits 10-11: 1 F16; dst size bits 8-9)
        char srcv[512];
        if (bits(w, 10, 2) == 1 && c->glsl) sprintf(srcv, "h2f((%s >> %du) & 0xFFFFu)", B(false), 16 * (int)bits(w, 41, 1));
        else if (bits(w, 10, 2) == 1) sprintf(srcv, "float(as_type<half2>(%s)[%d])", B(false), (int)bits(w, 41, 1));
        else strcpy(srcv, F(B(true)));
        const char *x = NA(srcv, bits(w, 45, 1), bits(w, 49, 1));
        int rnd = (int)bits(w, 39, 2);
        bool sgn = bits(w, 12, 1), i16 = bits(w, 8, 2) == 1;
        static const char *const rf[] = {"rint", "floor", "ceil", "trunc"};
        if (i16)
            sprintf(t, sgn ? "uint(int(clamp(%s(%s), -32768.0f, 32767.0f)))" : "uint(clamp(%s(%s), 0.0f, 65535.0f))", rf[rnd], x);
        else
            sprintf(t, sgn ? "uint(int(clamp(%s(%s), -2147483648.0f, 2147483520.0f)))" : "uint(clamp(%s(%s), 0.0f, 4294967040.0f))", rf[rnd], x);
        set_reg(c, d, t);
    } else if (OPM(0x5cb8000000000000ull, 0xfff8000000000000ull) || OPM(0x4cb8000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x38b8000000000000ull, 0xfef8000000000000ull)) {  // I2F
        bool sgn = bits(w, 13, 1);
        int sz = (int)bits(w, 10, 2), sel = (int)bits(w, 41, 2);
        char src[256];
        const char *bv = B(false);
        if (sz == 0) sprintf(src, sgn ? "int(char((%s >> %d) & 0xFF))" : "((%s >> %d) & 0xFFu)", bv, sel * 8);
        else if (sz == 1) sprintf(src, sgn ? "int(short((%s >> %d) & 0xFFFF))" : "((%s >> %d) & 0xFFFFu)", bv, sel * 8);
        else sprintf(src, sgn ? "int(%s)" : "%s", bv);
        if (sz >= 2 && c->glsl && maxwell_glsl_i2f_rne)  // (shader.h) high 24 bits exact, low 8 added: one rounding, to nearest even
            sprintf(u, sgn ? "(float(int(%s) >> 8) * 256.0f + float(int(%s) & 0xFF))" : "(float((%s) >> 8u) * 256.0f + float((%s) & 0xFFu))", bv, bv);
        else sprintf(u, "float(%s)", src);
        if (bits(w, 8, 2) == 1) {  // F16 result in the low half
            char h[700];
            snprintf(h, sizeof h, c->glsl ? "(packHalf2x16(vec2(%s, 0.0f)))" : "(uint(as_type<ushort>(half(%s))))",
                     NA(u, bits(w, 45, 1), bits(w, 49, 1)));
            set_reg(c, d, h);
        } else {
            set_reg(c, d, FRES(NA(u, bits(w, 45, 1), bits(w, 49, 1)), false));
        }
    } else if (OPM(0x5ca8000000000000ull, 0xfff8000000000000ull) || OPM(0x4ca8000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x38a8000000000000ull, 0xfef8000000000000ull)) {  // F2F (formats: 1 F16, 2 F32; bit 41 = high half)
        int dfmt = (int)bits(w, 8, 2), sfmt = (int)bits(w, 10, 2);
        char srcv[512];
        if (sfmt == 1 && c->glsl) sprintf(srcv, "h2f((%s >> %du) & 0xFFFFu)", B(false), 16 * (int)bits(w, 41, 1));
        else if (sfmt == 1) sprintf(srcv, "float(as_type<half2>(%s)[%d])", B(false), (int)bits(w, 41, 1));
        else strcpy(srcv, F(B(true)));
        const char *x = NA(srcv, bits(w, 45, 1), bits(w, 49, 1));
        int mode = (int)((bits(w, 39, 2)) | (bits(w, 42, 1) << 2));
        switch (mode) {
        case 4: sprintf(t, "rint(%s)", x); break;
        case 5: sprintf(t, "floor(%s)", x); break;
        case 6: sprintf(t, "ceil(%s)", x); break;
        case 7: sprintf(t, "trunc(%s)", x); break;
        default: sprintf(t, "%s", x);
        }
        if (dfmt == 1) {  // F16 result in the low half, high half zero
            char h[1100];
            snprintf(h, sizeof h, c->glsl ? "(packHalf2x16(vec2(%s, 0.0f)))" : "(uint(as_type<ushort>(half(%s))))",
                     bits(w, 50, 1) ? (sprintf(u, "saturate(%s)", t), u) : t);
            set_reg(c, d, h);
        } else {
            set_reg(c, d, FRES(t, bits(w, 50, 1)));
        }
    } else if (OPM(0x5c10000000000000ull, 0xfff8000000000000ull) || OPM(0x4c10000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3810000000000000ull, 0xfef8000000000000ull)) {  // IADD
        if (bits(w, 43, 1) || bits(w, 47, 1)) c->uses_cc = true;
        sprintf(t, "(%s%s + %s%s%s)", bits(w, 49, 1) ? "-" : "", R(a), bits(w, 48, 1) ? "-" : "", B(false),
                bits(w, 43, 1) ? " + cc" : "");
        if (bits(w, 47, 1)) {
            // (the addend's name: t<n> is a pool slot's #define with maxwell_pool_textures, so never t2: the same
            // text with the switch on or off)
            const char *t2 = "tcc";
            sp(&c->body, "    { uint s = %s%s; uint %s = %s%s; uint res = s + %s%s; cc = (res < s) ? 1u : 0u;\n", bits(w, 49, 1) ? "-" : "",
               R(a), t2, bits(w, 48, 1) ? "-" : "", B(false), t2, bits(w, 43, 1) ? " + cc" : "");
            cc_take(c, "res", bits(w, 43, 1));
            if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = res;\n", d); }
            sp(&c->body, "    }\n");
        } else {
            set_reg(c, d, t);
        }
    } else if (OPM(0x1c00000000000000ull, 0xfe00000000000000ull)) {  // IADD32I (CC bit 52, X bit 53)
        bool wcc = bits(w, 52, 1), x = bits(w, 53, 1);
        if (wcc || x) c->uses_cc = true;
        sp(&c->body, "    { ulong sum = ulong(%s%s) + ulong(0x%08xu)%s;%s\n", bits(w, 56, 1) ? "-" : "", R(a), (uint32_t)bits(w, 20, 32),
           x ? " + ulong(cc)" : "", wcc ? " cc = uint(sum >> 32) & 1u;" : "");
        if (wcc) cc_take(c, "uint(sum)", x);
        if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = uint(sum);\n", d); }
        sp(&c->body, "    }\n");
    } else if (OPM(0x5cc0000000000000ull, 0xfff0000000000000ull) || OPM(0x4cc0000000000000ull, 0xfff0000000000000ull) ||
               OPM(0x38c0000000000000ull, 0xfef0000000000000ull)) {  // IADD3
        bool wcc3 = bits(w, 47, 1), x3 = bits(w, 48, 1);
        if (wcc3 || x3) {  // carry in/out (64-bit address math)
            c->uses_cc = true;
            sp(&c->body, "    { ulong sum = ulong(%s%s) + ulong(%s%s) + ulong(%s%s)%s;\n", bits(w, 51, 1) ? "-" : "", R(a),
               bits(w, 50, 1) ? "-" : "", B(false), bits(w, 49, 1) ? "-" : "", R((int)bits(w, 39, 8)), x3 ? " + ulong(cc)" : "");
            if (wcc3) sp(&c->body, "      cc = uint(sum >> 32) & 1u;\n");
            if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = uint(sum);\n", d); }
            sp(&c->body, "    }\n");
        } else {
            sprintf(t, "(%s%s + %s%s + %s%s)", bits(w, 51, 1) ? "-" : "", R(a), bits(w, 50, 1) ? "-" : "", B(false),
                    bits(w, 49, 1) ? "-" : "", R((int)bits(w, 39, 8)));
            set_reg(c, d, t);
        }
    } else if (OPM(0x5c18000000000000ull, 0xfff8000000000000ull) || OPM(0x4c18000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3818000000000000ull, 0xfef8000000000000ull)) {  // ISCADD
        sprintf(t, "((%s%s << %du) + %s%s)", bits(w, 49, 1) ? "-" : "", R(a), (int)bits(w, 39, 5), bits(w, 48, 1) ? "-" : "",
                B(false));
        if (bits(w, 47, 1)) {  // .CC: carry out for a following IADD.X (64-bit address math)
            c->uses_cc = true;
            const char *t2 = "tcc";  // (as for IADD.CC)
            sp(&c->body, "    { uint s = %s%s << %du; uint %s = %s%s; uint res = s + %s; cc = (res < s) ? 1u : 0u;\n",
               bits(w, 49, 1) ? "-" : "", R(a), (int)bits(w, 39, 5), t2, bits(w, 48, 1) ? "-" : "", B(false), t2);
            cc_take(c, "res", false);
            if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = res;\n", d); }
            sp(&c->body, "    }\n");
        } else {
            set_reg(c, d, t);
        }
    } else if (OPM(0x5bd0000000000000ull, 0xfff8000000000000ull) || OPM(0x4bd0000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x36d0000000000000ull, 0xfef8000000000000ull) || OPM(0x5bd8000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x1800000000000000ull, 0xfc00000000000000ull)) {  // LEA, LEA.HI
        // Ryujinx EmitLea / EmitLeaHi (MIT, InstEmitIntegerArithmetic.cs; fields from InstDecoders.cs InstLea*, InstLeaHi*):
        // LEA: (A << sh, negated with .NEG) + B; LEA.HI: the high word of the 64-bit {C:A} << sh (negated as 64 bits)
        // + B. Ryujinx doesn't model .CC, .X or the predicate destination: those fail by name.
        bool hi = OPM(0x5bd8000000000000ull, 0xfff8000000000000ull) || OPM(0x1800000000000000ull, 0xfc00000000000000ull);
        bool hic = OPM(0x1800000000000000ull, 0xfc00000000000000ull);
        int sh = (int)(hic ? bits(w, 51, 5) : hi ? bits(w, 28, 5) : bits(w, 39, 5));
        bool neg = hic ? bits(w, 56, 1) : hi ? bits(w, 37, 1) : bits(w, 45, 1);
        bool xf = hic ? bits(w, 57, 1) : hi ? bits(w, 38, 1) : bits(w, 46, 1);
        if (bits(w, 47, 1)) fail(c, "lea.cc");
        else if (xf) fail(c, "lea.x");
        else if (bits(w, 48, 3) != 7) fail(c, "lea with a predicate destination");
        else if (!hi) {
            sprintf(t, "(%s(%s << %du) + %s)", neg ? "-" : "", R(a), sh, B(false));
            set_reg(c, d, t);
        } else {
            const char *bv = hic ? cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, alloca(128)) : R((int)bits(w, 20, 8));
            const char *cv = R((int)bits(w, 39, 8));
            if (sh) sprintf(u, "((%s >> %du) | (%s << %du))", R(a), 32 - sh, cv, sh);
            else snprintf(u, sizeof u, "%s", cv);
            if (neg) sprintf(t, "((~%s + ((%s << %du) == 0u ? 1u : 0u)) + %s)", u, R(a), sh, bv);
            else sprintf(t, "(%s + %s)", u, bv);
            set_reg(c, d, t);
        }
    } else if (OPM(0x1400000000000000ull, 0xfc00000000000000ull)) {  // ISCADD32I
        sprintf(t, "((%s << %du) + 0x%08xu)", R(a), (int)bits(w, 53, 5), (uint32_t)bits(w, 20, 32));
        set_reg(c, d, t);
    } else if (OPM(0x5b60000000000000ull, 0xfff0000000000000ull) || OPM(0x4b60000000000000ull, 0xfff0000000000000ull) ||
               OPM(0x3660000000000000ull, 0xfef0000000000000ull)) {  // ISETP
        char cmp[512];
        icmp_expr(cmp, (int)bits(w, 49, 3), R(a), B(false), bits(w, 48, 1));
        int p = (int)bits(w, 3, 3), q = (int)bits(w, 0, 3), bo = (int)bits(w, 45, 2);
        const char *pp = P((int)bits(w, 39, 3), bits(w, 42, 1));
        sp(&c->body, "    { bool cmp = %s; bool pp = %s;\n", cmp, pp);
        if (p != PT) { c->pred_used[p] = 1; sp(&c->body, "      p%d = cmp %s pp;\n", p, bool_op(bo)); }
        if (q != PT) { c->pred_used[q] = 1; sp(&c->body, "      p%d = !cmp %s pp;\n", q, bool_op(bo)); }
        sp(&c->body, "    }\n");
    } else if (OPM(0x5b50000000000000ull, 0xfff0000000000000ull) || OPM(0x4b50000000000000ull, 0xfff0000000000000ull) ||
               OPM(0x3650000000000000ull, 0xfef0000000000000ull)) {  // ISET
        char cmp[512];
        icmp_expr(cmp, (int)bits(w, 49, 3), R(a), B(false), bits(w, 48, 1));
        sprintf(t, "((%s) %s %s)", cmp, bool_op((int)bits(w, 45, 2)), P((int)bits(w, 39, 3), bits(w, 42, 1)));
        sprintf(u, bits(w, 44, 1) ? "(%s ? 0x3f800000u : 0u)" : "(%s ? 0xFFFFFFFFu : 0u)", t);
        set_reg(c, d, u);
    } else if (OPM(0x5c20000000000000ull, 0xfff8000000000000ull) || OPM(0x4c20000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3820000000000000ull, 0xfef8000000000000ull)) {  // IMNMX
        bool sgn = bits(w, 48, 1);
        const char *x = R(a), *y = B(false), *p = P((int)bits(w, 39, 3), bits(w, 42, 1));
        if (sgn) sprintf(t, "uint(%s ? min(int(%s), int(%s)) : max(int(%s), int(%s)))", p, x, y, x, y);
        else sprintf(t, "(%s ? min(%s, %s) : max(%s, %s))", p, x, y, x, y);
        set_reg(c, d, t);
    } else if (OPM(0x5c48000000000000ull, 0xfff8000000000000ull) || OPM(0x4c48000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3848000000000000ull, 0xfef8000000000000ull)) {  // SHL
        const char *bv = B(false);
        if (bits(w, 39, 1)) sprintf(t, "(%s << (%s & 31u))", R(a), bv);
        else sprintf(t, "((%s) >= 32u ? 0u : (%s << (%s)))", bv, R(a), bv);
        set_reg(c, d, t);
    } else if (OPM(0x5c28000000000000ull, 0xfff8000000000000ull) || OPM(0x4c28000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3828000000000000ull, 0xfef8000000000000ull)) {  // SHR
        const char *bv = B(false);
        bool sgn = bits(w, 48, 1);
        if (sgn) sprintf(t, "uint(int(%s) >> min(%s, 31u))", R(a), bv);
        else sprintf(t, "((%s) >= 32u ? 0u : (%s >> (%s)))", bv, R(a), bv);
        set_reg(c, d, t);
    } else if (OPM(0x5c40000000000000ull, 0xfff8000000000000ull) || OPM(0x4c40000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3840000000000000ull, 0xfef8000000000000ull)) {  // LOP
        char x[64], y[256];
        sprintf(x, bits(w, 39, 1) ? "(~%s)" : "%s", R(a));
        sprintf(y, bits(w, 40, 1) ? "(~%s)" : "%s", B(false));
        static const char *const ops[] = {"&", "|", "^", ""};
        int op = (int)bits(w, 41, 2);
        if (op == 3) sprintf(t, "%s", y);
        else sprintf(t, "(%s %s %s)", x, ops[op], y);
        int pd = (int)bits(w, 48, 3);
        if (pd != PT) {
            c->pred_used[pd] = 1;
            int pop = (int)bits(w, 44, 2);
            sp(&c->body, "    { uint res = %s;\n", t);
            if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = res;\n", d); }
            sp(&c->body, "      p%d = %s; }\n", pd, pop == 2 ? "(res == 0u)" : pop == 3 ? "(res != 0u)" : pop == 1 ? "true" : "false");
        } else {
            set_reg(c, d, t);
        }
    } else if (OPM(0x0400000000000000ull, 0xfc00000000000000ull)) {  // LOP32I
        char x[64], y[64];
        sprintf(x, bits(w, 55, 1) ? "(~%s)" : "%s", R(a));
        sprintf(y, bits(w, 56, 1) ? "(~0x%08xu)" : "0x%08xu", (uint32_t)bits(w, 20, 32));
        static const char *const ops[] = {"&", "|", "^", ""};
        int op = (int)bits(w, 53, 2);
        if (op == 3) sprintf(t, "%s", y);
        else sprintf(t, "(%s %s %s)", x, ops[op], y);
        set_reg(c, d, t);
    } else if (OPM(0x5be0000000000000ull, 0xfff8000000000000ull) || OPM(0x3c00000000000000ull, 0xfc00000000000000ull) ||
               OPM(0x0200000000000000ull, 0xfe00000000000000ull)) {  // LOP3
        uint32_t lut;
        const char *bv, *cv;
        char bb[256];
        if ((w >> 56) == 0x5b) { lut = (uint32_t)bits(w, 28, 8); bv = R((int)bits(w, 20, 8)); cv = R((int)bits(w, 39, 8)); }
        else if ((w >> 58) == 0xf) { lut = (uint32_t)bits(w, 48, 8); sprintf(bb, "0x%08xu", (uint32_t)((uint32_t)bits(w, 20, 19) | ((uint32_t)bits(w, 56, 1) << 19) | (bits(w, 56, 1) ? 0xFFF00000u : 0))); bv = bb; cv = R((int)bits(w, 39, 8)); }
        else { lut = (uint32_t)bits(w, 48, 8); bv = cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, bb); cv = R((int)bits(w, 39, 8)); }
        char e[1024] = "0u";
        // sum of minterms
        int first = 1;
        for (int i = 0; i < 8; i++) {
            if (!(lut & (1u << i))) continue;
            char term[256];
            sprintf(term, "(%s%s & %s%s & %s%s)", (i & 4) ? "" : "~", R(a), (i & 2) ? "" : "~", bv, (i & 1) ? "" : "~", cv);
            if (first) { strcpy(e, term); first = 0; }
            else { strcat(e, " | "); strcat(e, term); }
        }
        sprintf(t, "(%s)", e);
        set_reg(c, d, t);
    } else if (OPM(0x5c00000000000000ull, 0xfff8000000000000ull) || OPM(0x4c00000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3800000000000000ull, 0xfef8000000000000ull)) {  // BFE
        const char *bv = B(false);
        bool sgn = bits(w, 48, 1);
        char rv[64];
        const char *av = R(a);
        // .BREV (bit 40): the field is taken from the bit-reversed source (Ryujinx InstEmitBitfield.cs EmitBfe, MIT)
        if (bits(w, 40, 1)) { snprintf(rv, sizeof rv, c->glsl ? "bitfieldReverse(%s)" : "reverse_bits(%s)", av); av = rv; }
        sprintf(t, sgn ? "bfe_s(%s, %s)" : "bfe_u(%s, %s)", av, bv);
        set_reg(c, d, t);
    } else if (OPM(0x5bf0000000000000ull, 0xfff8000000000000ull) || OPM(0x4bf0000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x36f0000000000000ull, 0xfef8000000000000ull) || OPM(0x53f0000000000000ull, 0xfff8000000000000ull)) {  // BFI
        const char *bv, *cv;
        char cb[256];
        if (OPM(0x53f0000000000000ull, 0xfff8000000000000ull)) {
            bv = R((int)bits(w, 39, 8)); cv = cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, cb);
            sprintf(t, "bfi(%s, %s, %s)", R(a), cv, bv);  // insert a into base (cbuf) with b = position/length
            // bfi with cbuf form: B = REG_39 as position/length, C = cbuf as base
            sprintf(t, "bfi(%s, %s, %s)", R(a), bv, cv);
        } else {
            bv = B(false); cv = R((int)bits(w, 39, 8));
            sprintf(t, "bfi(%s, %s, %s)", R(a), bv, cv);
        }
        set_reg(c, d, t);
    } else if (OPM(0x5b00000000000000ull, 0xffc0000000000000ull) || OPM(0x4e00000000000000ull, 0xfe00000000000000ull) ||
               OPM(0x3600000000000000ull, 0xfec0000000000000ull) || OPM(0x5100000000000000ull, 0xff80000000000000ull)) {  // XMAD
        // per Ryujinx's InstXmad* decoders and EmitXmad
        const char *bv, *cv;
        char cb[256], bb[256];
        bool hb, psl, mrg, ext, ha = bits(w, 53, 1);
        int cmode;
        uint64_t top = w >> 56;
        if (top == 0x5b) {  // reg, reg
            bv = R((int)bits(w, 20, 8)); cv = R((int)bits(w, 39, 8));
            hb = bits(w, 35, 1); psl = bits(w, 36, 1); mrg = bits(w, 37, 1); ext = bits(w, 38, 1); cmode = (int)bits(w, 50, 3);
        } else if ((top & 0xfe) == 0x4e) {  // cbuf B
            bv = cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, cb); cv = R((int)bits(w, 39, 8));
            hb = bits(w, 52, 1); psl = bits(w, 55, 1); mrg = bits(w, 56, 1); ext = bits(w, 54, 1); cmode = (int)bits(w, 50, 2);
        } else if ((top & 0xfe) == 0x36) {  // imm16 B
            sprintf(bb, "0x%xu", (uint32_t)bits(w, 20, 16)); bv = bb; cv = R((int)bits(w, 39, 8));
            hb = false; psl = bits(w, 36, 1); mrg = bits(w, 37, 1); ext = bits(w, 38, 1); cmode = (int)bits(w, 50, 3);
        } else {  // 0x51: B = reg39, C = cbuf
            bv = R((int)bits(w, 39, 8)); cv = cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, cb);
            hb = bits(w, 52, 1); psl = false; mrg = false; ext = bits(w, 54, 1); cmode = (int)bits(w, 50, 2);
        }
        bool sa = bits(w, 48, 1), sb = bits(w, 49, 1), wcc = bits(w, 47, 1);
        if (ext || wcc) c->uses_cc = true;
        sp(&c->body, "    { uint xa = (%s >> %d) & 0xFFFFu; uint xb = (%s >> %d) & 0xFFFFu; uint xbu = %s;\n", R(a), ha ? 16 : 0, bv, hb ? 16 : 0, bv);
        if (sa) sp(&c->body, "      xa = uint(int(short(xa)));\n");
        if (sb) sp(&c->body, "      xb = uint(int(short(xb)));\n");
        sp(&c->body, "      uint prod = xa * xb;%s\n", psl ? " prod <<= 16;" : "");
        switch (cmode) {
        case 1: sp(&c->body, "      uint cc_ = %s & 0xFFFFu;\n", cv); break;                                  // clo
        case 2: sp(&c->body, "      uint cc_ = %s >> 16;\n", cv); break;                                      // chi
        case 3: sp(&c->body, "      uint cc_ = %s - (((xa >> 31) << 16) + ((xb >> 31) << 16));\n", cv); break;  // csfu
        case 4: sp(&c->body, "      uint cc_ = %s + (xbu << 16);\n", cv); break;                              // cbcc
        default: sp(&c->body, "      uint cc_ = %s;\n", cv);                                                  // cfull
        }
        if (ext) sp(&c->body, "      uint res = prod + (cc & 1u);\n");
        else sp(&c->body, "      uint res = prod + cc_;\n");
        if (wcc) sp(&c->body, "      cc = (res < prod) ? 1u : 0u;\n");
        if (mrg) sp(&c->body, "      res = (res & 0xFFFFu) | (xbu << 16);\n");
        if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = res;\n", d); }
        sp(&c->body, "    }\n");
    } else if (OPM(0x5090000000000000ull, 0xfff8000000000000ull)) {  // PSETP
        const char *pa = P((int)bits(w, 12, 3), bits(w, 15, 1)), *pb = P((int)bits(w, 29, 3), bits(w, 32, 1));
        const char *pcc = P((int)bits(w, 39, 3), bits(w, 42, 1));
        int bo1 = (int)bits(w, 24, 2), bo2 = (int)bits(w, 45, 2);
        int p = (int)bits(w, 3, 3), q = (int)bits(w, 0, 3);
        sp(&c->body, "    { bool v = (%s %s %s); bool pp = %s;\n", pa, bool_op(bo1), pb, pcc);
        if (p != PT) { c->pred_used[p] = 1; sp(&c->body, "      p%d = v %s pp;\n", p, bool_op(bo2)); }
        if (q != PT) { c->pred_used[q] = 1; sp(&c->body, "      p%d = !v %s pp;\n", q, bool_op(bo2)); }
        sp(&c->body, "    }\n");
    } else if (OPM(0x5088000000000000ull, 0xfff8000000000000ull)) {  // PSET
        const char *pa = P((int)bits(w, 12, 3), bits(w, 15, 1)), *pb = P((int)bits(w, 29, 3), bits(w, 32, 1));
        sprintf(t, "(((%s %s %s)) %s %s)", pa, bool_op((int)bits(w, 24, 2)), pb, bool_op((int)bits(w, 45, 2)),
                P((int)bits(w, 39, 3), bits(w, 42, 1)));
        sprintf(u, bits(w, 44, 1) ? "(%s ? 0x3f800000u : 0u)" : "(%s ? 0xFFFFFFFFu : 0u)", t);
        set_reg(c, d, u);
    } else if (OPM(0xf0c8000000000000ull, 0xfff8000000000000ull)) {  // S2R
        int sr = (int)bits(w, 20, 8);
        switch (sr) {
        case 0x12: set_reg(c, d, "0xbf800000u"); break;  // y_direction: -1 (lower-left)
        case 0x13: set_reg(c, d, s2r_thread_kill(c)); break;  // SR_THREAD_KILL
        // SR_WSCALEFACTOR_XY / _Z (0x1e / 0x1f; Ryujinx's names, MIT: InstDecoders SReg): 0, as Ryujinx reads them.
        // GLSLC vertex shaders (several games) read them for the cull test of VOTE.VTG + EXIT.FCSM_TR, the
        // optional early out the translator drops (flow_never). A taint pass over each program's branch graph finds
        // that the values reach no output, store or branch in 8,690 of the corpora's 8,856 such programs; the other
        // 166 aren't proven either way (s2r-gaps-20261111). Vulkan has no clip-space W scaling outside
        // VK_NV_clip_space_w_scaling.
        case 0x1e: case 0x1f: set_reg(c, d, "0u"); break;
        case 0x21: set_reg(c, d, "tid.x"); break;
        case 0x22: set_reg(c, d, "tid.y"); break;
        case 0x23: set_reg(c, d, "tid.z"); break;
        case 0x25: set_reg(c, d, "ctaid.x"); break;
        case 0x26: set_reg(c, d, "ctaid.y"); break;
        case 0x27: set_reg(c, d, "ctaid.z"); break;
        case 0x00: { const char *l = s2r_lane(c); set_reg(c, d, l ? l : "0u"); } break;  // SR_LANEID
        case 0x38: case 0x39: case 0x3a: case 0x3b: case 0x3c: s2r_lanemask(c, sr, t); set_reg(c, d, t); break;
        // The rest read 0. In the corpora (s2r-gaps-20261111): SR_ORDERING_TICKET / SR_AFFINITY (0x0f / 0x1c) only in
        // fragment-shader interlock code that also needs CAL; SR_INVOCATION_ID / _INFO and the CBE registers (0x11,
        // 0x1d, 0x15 / 0x16) only in geometry and tessellation stages, which aren't translated.
        default: sprintf(t, "0u /* sr %#x */", sr); set_reg(c, d, t);
        }
    } else if (OPM(0xefe8000000000000ull, 0xfff8000000000000ull)) {  // PIXLD
        // Field layout as in Ryujinx's InstPixld (mode at bit 31, SrcA 8, Imm8 20, DestPred 45); Ryujinx leaves
        // the op unimplemented, so the meaning of the modes is taken from Mesa NAK (MIT), which emits
        // PIXLD.MY_INDEX for load_sample_id and PIXLD.COVMASK for load_sample_mask_in.
        int mode = (int)bits(w, 31, 3);
        if (c->stage != STAGE_FRAGMENT) fail(c, "pixld outside a fragment shader");
        else if (bits(w, 8, 8) != 255 || bits(w, 20, 8) != 0 || bits(w, 45, 3) != 7)
            fail(c, "pixld with an address or a predicate destination");
        else if (mode == 5) { c->uses_sample_id = true; set_reg(c, d, "sample_id"); }
        else if (mode == 1) { c->uses_sample_mask = true; set_reg(c, d, "sample_mask"); }
        else fail(c, "pixld mode %d", mode);
    } else if (OPM(0x5c30000000000000ull, 0xfff8000000000000ull) || OPM(0x4c30000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3830000000000000ull, 0xfef8000000000000ull)) {  // FLO
        // FLO: index of the highest set bit (.S32, bit 48: of the highest bit that differs from the sign), ~0 when
        // there is none. Bit 40 inverts the operand first; bit 41 (.SH) answers the shift that brings that bit to
        // bit 31 (31 - index; still ~0 when there is none): a game that walks a bit mask with BREV + FLO.SH clears
        // the wrong bit without it, and its loop never ends (a port's GPU hang).
        char inv[160];
        const char *bv = B(false);
        if (bits(w, 40, 1)) { snprintf(inv, sizeof inv, "(~%s)", bv); bv = inv; }
        if (bits(w, 41, 1)) sprintf(t, "(%s == 0u ? 0xffffffffu : clz(%s))", bv, bv);
        else sprintf(t, bits(w, 48, 1) ? "(int(%s) < 0 ? (31u - clz(~%s)) : (31u - clz(%s)))" : "(31u - clz(%s))", bv, bv, bv);
        set_reg(c, d, t);
    } else if (OPM(0x5c08000000000000ull, 0xfff8000000000000ull) || OPM(0x4c08000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3808000000000000ull, 0xfef8000000000000ull)) {  // POPC
        sprintf(t, bits(w, 40, 1) ? "popcount(~%s)" : "popcount(%s)", B(false));
        set_reg(c, d, t);
    } else if (OPM(0x5c38000000000000ull, 0xfff8000000000000ull) || OPM(0x4c38000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x3838000000000000ull, 0xfef8000000000000ull)) {  // IMUL
        if (bits(w, 39, 1)) sprintf(t, bits(w, 40, 1) ? "uint(mulhi(int(%s), int(%s)))" : "mulhi(%s, %s)", R(a), B(false));
        else sprintf(t, "(%s * %s)", R(a), B(false));
        set_reg(c, d, t);
    } else if (OPM(0x1f00000000000000ull, 0xff00000000000000ull)) {  // IMUL32I
        sprintf(t, "(%s * 0x%08xu)", R(a), (uint32_t)bits(w, 20, 32));
        set_reg(c, d, t);
    } else if (OPM(0x5ce0000000000000ull, 0xfff8000000000000ull) || OPM(0x4ce0000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x38e0000000000000ull, 0xfef8000000000000ull)) {  // I2I
        int dt = (int)((bits(w, 8, 2)) | (bits(w, 12, 1) << 2)), st = (int)((bits(w, 10, 2)) | (bits(w, 13, 1) << 2));
        int sel = (int)bits(w, 41, 2);
        char src[256];
        const char *bv = B(false);
        int ssz = st & 3;
        bool ssg = st & 4;
        if (ssz == 0) sprintf(src, ssg ? "int(char((%s >> %d) & 0xFFu))" : "int((%s >> %d) & 0xFFu)", bv, sel * 8);
        else if (ssz == 1) sprintf(src, ssg ? "int(short((%s >> %d) & 0xFFFFu))" : "int((%s >> %d) & 0xFFFFu)", bv, sel * 8);
        else sprintf(src, "int(%s)", bv);
        if (bits(w, 49, 1)) { sprintf(u, "abs(%s)", src); strcpy(src, u); }
        if (bits(w, 45, 1)) { sprintf(u, "(-%s)", src); strcpy(src, u); }
        int dsz = dt & 3;
        bool dsg = dt & 4, sat = bits(w, 50, 1);
        if (sat && !ssg) {  // .SAT from an unsigned source: compare unsigned (a U32 value above 0x7FFFFFFF isn't negative)
            static const char *const hi[2][3] = {{"0xFFu", "0xFFFFu", ""}, {"0x7Fu", "0x7FFFu", "0x7FFFFFFFu"}};
            if (dsz < 2 || dsg) sprintf(t, "min(uint(%s), %s)", src, hi[dsg][dsz < 2 ? dsz : 2]);
            else sprintf(t, "uint(%s)", src);
        } else if (dsz == 0) sprintf(t, sat ? (dsg ? "uint(clamp(%s, -128, 127))" : "uint(clamp(%s, 0, 255))") : "(uint(%s) & 0xFFu)", src);
        else if (dsz == 1) sprintf(t, sat ? (dsg ? "uint(clamp(%s, -32768, 32767))" : "uint(clamp(%s, 0, 65535))") : "(uint(%s) & 0xFFFFu)", src);
        else if (sat && !dsg) sprintf(t, "uint(max(%s, 0))", src);  // S32 -> U32 .SAT: negatives become 0
        else sprintf(t, "uint(%s)", src);
        set_reg(c, d, t);
        if (bits(w, 47, 1)) {  // .CC: zero/sign flags of the result
            c->uses_cc = true;
            sp(&c->body, "    { uint ccv = %s; ccz = ccv == 0u; ccs = int(ccv) < 0; }\n", t);
        }
    } else if (OPM(0x5bc0000000000000ull, 0xfff0000000000000ull) || OPM(0x4bc0000000000000ull, 0xfff0000000000000ull) ||
               OPM(0x36c0000000000000ull, 0xfef0000000000000ull) || OPM(0x53c0000000000000ull, 0xfff0000000000000ull)) {  // PRMT
        const char *bv, *cv;
        char cb[256];
        if (OPM(0x53c0000000000000ull, 0xfff0000000000000ull)) { bv = R((int)bits(w, 39, 8)); cv = cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, cb); }
        else { bv = B(false); cv = R((int)bits(w, 39, 8)); }
        if (bits(w, 48, 4)) fail(c, "prmt mode");
        sprintf(t, "prmt(%s, %s, %s)", R(a), cv, bv);
        set_reg(c, d, t);
    } else if (OPM(0x5cf8000000000000ull, 0xfff8000000000000ull) || OPM(0x38f8000000000000ull, 0xfef8000000000000ull) ||
               OPM(0x5bf8000000000000ull, 0xfff8000000000000ull) || OPM(0x36f8000000000000ull, 0xfef8000000000000ull)) {  // SHF
        // funnel shift of hi:lo (C:A). .W (bit 50) wraps the shift amount, otherwise it's clamped to the width;
        // bits 37-38: 2 .U64 / 3 .S64 shift the full 64 bits (width 64), else 32. The immediate is 6 bits (20-25:
        // bits 37-38 of the 19-bit B immediate are the width field). .CC / .X / .HI (47-49) aren't modelled.
        bool right = (w >> 56) == 0x5c || (w >> 57) == (0x38 >> 1);
        if (bits(w, 47, 3)) { fail(c, "shf cc/x/hi"); return; }
        char shb[16];
        const char *sh = ((w >> 60) == 3) ? (sprintf(shb, "%uu", (unsigned)bits(w, 20, 6)), shb) : R((int)bits(w, 20, 8));
        const char *hi = R((int)bits(w, 39, 8));
        int width = bits(w, 38, 1) ? 64 : 32;
        bool s64 = bits(w, 37, 2) == 3, wrap = bits(w, 50, 1);
        sp(&c->body, wrap ? "    { uint s = %s & %du; ulong v = (ulong(%s) << 32) | ulong(%s);\n"
                          : "    { uint s = min(%s, %du); ulong v = (ulong(%s) << 32) | ulong(%s);\n",
           sh, wrap ? width - 1 : width, hi, R(a));
        if (right && width == 64)
            sprintf(t, "s >= 64u ? %s : uint(%s >> s)", s64 ? "uint(int(v >> 32) >> 31)" : "0u", s64 ? "long(v)" : "v");
        else if (right) sprintf(t, "uint(v >> s)");
        else if (width == 64) sprintf(t, "s >= 64u ? 0u : uint((v << s) >> 32)");
        else sprintf(t, "uint((v << s) >> 32)");
        if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = %s;\n", d, t); }
        sp(&c->body, "    }\n");
    } else if (OPM(0xeed0000000000000ull, 0xfff8000000000000ull) || OPM(0xeed8000000000000ull, 0xfff8000000000000ull)) {  // LDG / STG
        bool store = bits(w, 51, 1);
        bool wide = bits(w, 45, 1);
        int size = (int)bits(w, 48, 3);
        int64_t off = sbits(w, 20, 24);
        char addr[256];
        if (a == RZ) sprintf(addr, "ulong(%lld)", (long long)off);
        else if (wide) sprintf(addr, "((ulong(%s) << 32 | ulong(%s)) + ulong(%lld))", R(a + 1), R(a), (long long)off);
        else sprintf(addr, "(ulong(%s) + ulong(%lld))", R(a), (long long)off);
        int nw = size == 5 ? 2 : size >= 6 ? 4 : 1;
        int gk = c->gss_slot && !store ? c->gss_slot[pc / 8] : -1;
        if (gk >= 0) gss_load(c, gk, addr, size, nw, d);  // (its own buffer; outside it, the heap below or zeros)
        if (gk < 0 || !c->gss_only) {
        c->info->uses_gmem = true;
        sp(&c->body, "    { ulong ga = %s - 0x%llxul; bool ok = ga < 0x%llxul;\n", addr,
           (unsigned long long)maxwell_gmem_base, (unsigned long long)maxwell_gmem_size);
        static const char *const ld_small[] = {"uint(gmem[ga])", "uint(int(char(gmem[ga])))",
                                               "uint(*(device ushort *)(gmem + ga))", "uint(int(*(device short *)(gmem + ga)))"};
        bool lazy_wide = c->glsl && maxwell_gmem_chunk_shift && maxwell_gmem_lazy && nw > 1;  // (one chunk check per access)
        if (c->glsl && (c->stage == STAGE_COMPUTE || maxwell_gmem_mirror)) {
            // Compute (Vulkan): the guest heap is host memory across PCIe on a discrete GPU, and a shader storing to
            // it in a loop crawls (the little chain chomps in Madam MeowMeow's house: ~4 ms a dispatch, ~0.07 ms without
            // the heap stores). The dispatch's storage buffers are copied to a device-local buffer (gfast_, address
            // table gmap: exec.c gfast_prepare) and back after it: loads and stores inside them use that copy.
            // Anything outside the table goes to the heap as before.
            c->info->uses_gmem_map = true;
            static const char *const gl_small[] = {
                "(%s >> (uint(ga & 3ul) * 8u)) & 0xFFu", "uint(sx8(%s >> (uint(ga & 3ul) * 8u)))",
                "(%s >> (uint(ga & 2ul) * 8u)) & 0xFFFFu", "uint(sx16(%s >> (uint(ga & 2ul) * 8u)))"};
            // (a store: flags its range; not with copies - nothing reads the flags)
            // (copies: the table holds 64-bit offsets from the heap base - ranges outside the heap, e.g. physical memory a
            //  port maps in the alias region, are in it too - so no heap window test before the lookup)
            if (maxwell_gmem_mirror) sp(&c->body, "      uint fw = gfind(ga);\n");
            else sp(&c->body, "      uint fw = ok ? %s(uint(ga)) : 0xFFFFFFFFu;\n", store ? "gfindw" : "gfind");
            // (copies: outside the table there is no heap to fall back to - reads are 0, stores are dropped)
            const char *heap = maxwell_gmem_mirror ? "false" : "ok";
            if (!store) {
                if (size < 4) {
                    if (d != RZ) {
                        char fast[160], slow[160];
                        snprintf(fast, sizeof fast, gl_small[size], "gfast_.w[fw]");
                        snprintf(slow, sizeof slow, gl_small[size], "GMR(uint(ga >> 2))");
                        c->reg_used[d] = 1;
                        if (maxwell_gmem_mirror) sp(&c->body, "      r%d = fw != 0xFFFFFFFFu ? %s : 0u;\n", d, fast);
                        else sp(&c->body, "      r%d = fw != 0xFFFFFFFFu ? %s : ok ? %s : 0u;\n", d, fast, slow);
                    }
                } else if (lazy_wide) {
                    sp(&c->body, "      { uvec%d t = fw != 0xFFFFFFFFu ? uvec%d(", nw, nw);
                    for (int k = 0; k < nw; k++) sp(&c->body, "%sgfast_.w[fw + %du]", k ? ", " : "", k);
                    sp(&c->body, ") : ok ? GMR%d(uint(ga >> 2)) : uvec%d(0u);\n", nw, nw);
                    for (int k = 0; k < nw; k++)
                        if (d != RZ && d + k < RZ) { c->reg_used[d + k] = 1; sp(&c->body, "        r%d = t[%d];\n", d + k, k); }
                    sp(&c->body, "      }\n");
                } else {
                    for (int k = 0; k < nw; k++)
                        if (d != RZ && d + k < RZ) {
                            c->reg_used[d + k] = 1;
                            if (maxwell_gmem_mirror) sp(&c->body, "      r%d = fw != 0xFFFFFFFFu ? gfast_.w[fw + %du] : 0u;\n", d + k, k);
                            else sp(&c->body, "      r%d = fw != 0xFFFFFFFFu ? gfast_.w[fw + %du] : ok ? GMR(uint(ga >> 2) + %du) : 0u;\n",
                                    d + k, k, k);
                        }
                }
            } else {
                c->uses_gmem_store = true;
                c->info->uses_gmem_store = true;
                if (size < 4) {
                    uint32_t m = size < 2 ? 0xFFu : 0xFFFFu;
                    const char *bm = size < 2 ? "3ul" : "2ul";
                    sp(&c->body, "      if (%s) { uint sh = uint(ga & %s) * 8u; uint v = (%s & 0x%xu) << sh;\n",
                       maxwell_gmem_mirror ? "fw != 0xFFFFFFFFu" : "ok", bm, R(d), m);
                    sp(&c->body, "        if (fw != 0xFFFFFFFFu) { atomicAnd(gfast_.w[fw], ~(0x%xu << sh)); atomicOr(gfast_.w[fw], v); }\n", m);
                    if (maxwell_gmem_mirror) sp(&c->body, "      }\n");
                    else sp(&c->body, "        else { GMAND(uint(ga >> 2), ~(0x%xu << sh)); GMOR(uint(ga >> 2), v); } }\n", m);
                } else if (lazy_wide) {
                    for (int k = 0; k < nw; k++) sp(&c->body, "      if (fw != 0xFFFFFFFFu) gfast_.w[fw + %du] = %s;\n", k, R(d == RZ ? RZ : d + k));
                    sp(&c->body, "      if (fw == 0xFFFFFFFFu && ok) GMW%d(uint(ga >> 2), uvec%d(", nw, nw);
                    for (int k = 0; k < nw; k++) sp(&c->body, "%s%s", k ? ", " : "", R(d == RZ ? RZ : d + k));
                    sp(&c->body, "));\n");
                } else {
                    for (int k = 0; k < nw; k++)
                        sp(&c->body, "      if (fw != 0xFFFFFFFFu) gfast_.w[fw + %du] = %s; else if (%s) GMW(uint(ga >> 2) + %du, %s);\n", k,
                           R(d == RZ ? RZ : d + k), heap, k, R(d == RZ ? RZ : d + k));
                }
            }
        } else if (c->glsl) {  // 32-bit words (GMR / GMW / GMAND / GMOR: the prelude); sub-word accesses within the containing word
            static const char *const gl_small[] = {
                "(GMR(uint(ga >> 2)) >> (uint(ga & 3ul) * 8u)) & 0xFFu",
                "uint(sx8(GMR(uint(ga >> 2)) >> (uint(ga & 3ul) * 8u)))",
                "(GMR(uint(ga >> 2)) >> (uint(ga & 2ul) * 8u)) & 0xFFFFu",
                "uint(sx16(GMR(uint(ga >> 2)) >> (uint(ga & 2ul) * 8u)))"};
            if (!store) {
                if (size < 4) {
                    if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      if (ok) r%d = %s; else r%d = 0u;\n", d, gl_small[size], d); }
                } else if (lazy_wide) {  // (one bounds check and address for the whole aligned access)
                    sp(&c->body, "      { uvec%d t = ok ? GMR%d(uint(ga >> 2)) : uvec%d(0u);\n", nw, nw, nw);
                    for (int k = 0; k < nw; k++)
                        if (d != RZ && d + k < RZ) { c->reg_used[d + k] = 1; sp(&c->body, "        r%d = t[%d];\n", d + k, k); }
                    sp(&c->body, "      }\n");
                } else {
                    for (int k = 0; k < nw; k++)
                        if (d != RZ && d + k < RZ) {
                            c->reg_used[d + k] = 1;
                            sp(&c->body, "      if (ok) r%d = GMR(uint(ga >> 2) + %du); else r%d = 0u;\n", d + k, k, d + k);
                        }
                }
            } else {
                c->uses_gmem_store = true;
                c->info->uses_gmem_store = true;  // (the draw marks the pages it stores to: vertex cache copies go stale)
                if (size < 4)
                    sp(&c->body, "      if (ok) { uint wi = uint(ga >> 2); uint sh = uint(ga & %s) * 8u; GMAND(wi, ~(0x%xu << sh)); "
                       "GMOR(wi, (%s & 0x%xu) << sh); }\n", size < 2 ? "3ul" : "2ul", size < 2 ? 0xFFu : 0xFFFFu, R(d),
                       size < 2 ? 0xFFu : 0xFFFFu);
                else if (lazy_wide) {
                    sp(&c->body, "      if (ok) GMW%d(uint(ga >> 2), uvec%d(", nw, nw);
                    for (int k = 0; k < nw; k++) sp(&c->body, "%s%s", k ? ", " : "", R(d == RZ ? RZ : d + k));
                    sp(&c->body, "));\n");
                } else
                    for (int k = 0; k < nw; k++)
                        sp(&c->body, "      if (ok) GMW(uint(ga >> 2) + %du, %s);\n", k, R(d == RZ ? RZ : d + k));
            }
        } else if (!store) {
            if (size < 4) {
                if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = ok ? %s : 0u;\n", d, ld_small[size]); }
            } else {
                for (int k = 0; k < nw; k++)
                    if (d != RZ && d + k < RZ) { c->reg_used[d + k] = 1; sp(&c->body, "      r%d = ok ? *(device uint *)(gmem + ga + %du) : 0u;\n", d + k, k * 4); }
            }
        } else {
            if (size == 0 || size == 1) sp(&c->body, "      if (ok) gmem[ga] = uchar(%s);\n", R(d));
            else if (size == 2 || size == 3) sp(&c->body, "      if (ok) *(device ushort *)(gmem + ga) = ushort(%s);\n", R(d));
            else
                for (int k = 0; k < nw; k++)
                    sp(&c->body, "      if (ok) *(device uint *)(gmem + ga + %du) = %s;\n", k * 4, R(d == RZ ? RZ : d + k));
        }
        sp(&c->body, "    }\n");
        } else {  // (no heap: outside its buffer an access reads 0, as with the copies' table)
            for (int k = 0; k < (size < 4 ? 1 : nw); k++)
                if (d != RZ && d + k < RZ) { c->reg_used[d + k] = 1; sp(&c->body, "      r%d = 0u;\n", d + k); }
        }
        if (gk >= 0) sp(&c->body, "    } }\n");
    } else if (emit_half(c, w)) {
    } else if (OPM(0x50f8000000000000ull, 0xfff8000000000000ull)) {  // FSWZADD
        // per quad lane (laneid & 3), 2 bits of the swizzle pick: a+b, b-a, a-b, b
        uint32_t swz = (uint32_t)bits(w, 28, 8);
        if (c->stage != STAGE_FRAGMENT) {
            sprintf(t, "as_type<uint>(%s + %s)", F(R(a)), F(R((int)bits(w, 20, 8))));
        } else {
            c->uses_lane = true;
            sprintf(t, "as_type<uint>(fswzadd(%s, %s, 0x%02xu, lane))", F(R(a)), F(R((int)bits(w, 20, 8))), swz);
        }
        set_reg(c, d, t);
    } else if (OPM(0x5b40000000000000ull, 0xfff0000000000000ull) || OPM(0x4b40000000000000ull, 0xfff0000000000000ull) ||
               OPM(0x3640000000000000ull, 0xfef0000000000000ull) || OPM(0x5340000000000000ull, 0xfff0000000000000ull)) {  // ICMP
        char cmp[512], cb[256], bb[256];
        const char *bv, *cv;
        if (OPM(0x5340000000000000ull, 0xfff0000000000000ull)) {
            bv = R((int)bits(w, 39, 8));
            cv = cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, cb);
        } else {
            bv = operand_b(c, w, false, bb);
            cv = R((int)bits(w, 39, 8));
        }
        icmp_expr(cmp, (int)bits(w, 49, 3), cv, "0u", bits(w, 48, 1));
        sprintf(t, "(%s ? %s : %s)", cmp, R(a), bv);
        set_reg(c, d, t);
    } else if (OPM(0xef40000000000000ull, 0xfff8000000000000ull) || OPM(0xef50000000000000ull, 0xfff8000000000000ull)) {  // LDL / STL
        // thread-private local memory, modelled as a word array (byte/short accesses within a word)
        bool store = bits(w, 52, 1);
        int size = (int)bits(w, 48, 3);
        int32_t off = (int32_t)sbits(w, 20, 24);
        c->uses_local = true;
        char addr[128];
        if (a == RZ) sprintf(addr, "%du", off);
        else sprintf(addr, "(%s + %du)", R(a), (uint32_t)off);
        int nw = size == 5 ? 2 : size >= 6 ? 4 : 1;
        sp(&c->body, "    { uint la = %s;\n", addr);
        if (!store) {
            if (size < 4) {
                static const char *const ext[] = {"(v >> sh) & 0xFFu", "uint(int(char((v >> sh) & 0xFFu)))", "(v >> sh) & 0xFFFFu",
                                                  "uint(int(short((v >> sh) & 0xFFFFu)))"};
                if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      uint v = lmem[(la >> 2) & %du]; uint sh = (la & 3u) * 8u; r%d = %s;\n", c->lmem_words - 1, d, ext[size]); }
            } else {
                for (int k = 0; k < nw; k++)
                    if (d != RZ && d + k < RZ) { c->reg_used[d + k] = 1; sp(&c->body, "      r%d = lmem[((la >> 2) + %du) & %du];\n", d + k, k, c->lmem_words - 1); }
            }
        } else {
            if (size < 4) {
                uint32_t m = size < 2 ? 0xFFu : 0xFFFFu;
                sp(&c->body, "      uint sh = (la & 3u) * 8u; uint i = (la >> 2) & %du; lmem[i] = (lmem[i] & ~(0x%xu << sh)) | ((%s & 0x%xu) << sh);\n",
                   c->lmem_words - 1, m, R(d), m);
            } else {
                for (int k = 0; k < nw; k++)
                    sp(&c->body, "      lmem[((la >> 2) + %du) & %du] = %s;\n", k, c->lmem_words - 1, R(d == RZ ? RZ : d + k));
            }
        }
        sp(&c->body, "    }\n");
    } else if (OPM(0xef10000000000000ull, 0xfff8000000000000ull)) {  // SHFL
        int mode = (int)bits(w, 30, 2);
        char bb[32];
        const char *bv = bits(w, 28, 1) ? (sprintf(bb, "%uu", (unsigned)bits(w, 20, 5)), bb) : R((int)bits(w, 20, 8));
        int pd = (int)bits(w, 48, 3);
        unsigned imm = (unsigned)bits(w, 20, 5);
        bool seg = shfl_segment(c, w, d, a, bv, pd);  // (NXGLUE_DEBUG_FEATURE=shfl_segment, default) per Maxwell, pred included
        if (seg) {
        } else if (c->stage == STAGE_VERTEX) {
            set_reg(c, d, R(a));  // no SIMD-group functions in vertex functions: lane-local value
        } else if (c->glsl && maxwell_glsl_quad_deriv && c->stage == STAGE_FRAGMENT) {
            // (maxwell_glsl_quad_deriv: the driver has no subgroup shuffles in fragment shaders) a quad xor with an
            // immediate lane mask 1 / 2 / 3 takes the neighbour's value from the fine derivatives (nvq_xor*); any other
            // shuffle keeps the invocation's own value
            if (mode == 3 && bits(w, 28, 1) && imm >= 1 && imm <= 3) {
                sprintf(t, "floatBitsToUint(nvq_xor%u(uintBitsToFloat(%s)))", imm, R(a));
                c->quad_deriv_used = true;
                set_reg(c, d, t);
            } else set_reg(c, d, R(a));
        } else if (c->glsl) {  // a quad xor (lane mask < 4) is the subgroup xor within the quad
            static const char *const fn[] = {"subgroupShuffle", "subgroupShuffleUp", "subgroupShuffleDown", "subgroupShuffleXor"};
            const char *q = mode == 3 && bits(w, 28, 1) ? quad_swap_fn(c, imm) : NULL;  // (fragment: the quad swap)
            if (q) sprintf(t, "%s(%s)", q, R(a));
            else sprintf(t, "%s(%s, uint(%s))", fn[mode], R(a), bv);
            set_reg(c, d, t);
        } else if (mode == 3) {
            bool quad = bits(w, 28, 1) && bits(w, 20, 5) < 4;
            sprintf(t, quad ? "quad_shuffle_xor(%s, ushort(%s))" : "simd_shuffle_xor(%s, ushort(%s))", R(a), bv);
            set_reg(c, d, t);
        } else {
            static const char *const fn[] = {"simd_shuffle", "simd_shuffle_up", "simd_shuffle_down"};
            sprintf(t, "%s(%s, ushort(%s))", fn[mode], R(a), bv);
            set_reg(c, d, t);
        }
        if (!seg && pd != PT) { c->pred_used[pd] = 1; sp(&c->body, "    p%d = true;\n", pd); }
    } else if (OPM(0x38f0000000000000ull, 0xfef8000000000000ull) || OPM(0x5cf0000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x4cf0000000000000ull, 0xfff8000000000000ull)) {  // R2P
        if (bits(w, 40, 1)) { fail(c, "r2p cc"); }
        int shift = (int)bits(w, 41, 2) * 8;
        const char *mask = B(false);
        for (int i = 0; i < 7; i++) {
            c->pred_used[i] = 1;
            sp(&c->body, c->glsl ? "    if (((%s >> %du) & 1u) != 0u) p%d = ((%s >> %du) & 1u) != 0u;\n"
                                 : "    if ((%s >> %du) & 1u) p%d = ((%s >> %du) & 1u) != 0u;\n", mask, i, i, R(a), shift + i);
        }
    } else if (OPM(0x38e8000000000000ull, 0xfef8000000000000ull) || OPM(0x5ce8000000000000ull, 0xfff8000000000000ull) ||
               OPM(0x4ce8000000000000ull, 0xfff8000000000000ull)) {  // P2R
        int shift = (int)bits(w, 41, 2) * 8;
        const char *mask = B(false);
        if (bits(w, 40, 1)) {  // .CC: the flags Z, S, C, O as bits 0-3 (overflow isn't tracked: 0)
            c->uses_cc = true;
            sp(&c->body, "    { uint pr = (ccz ? 1u : 0u) | (ccs ? 2u : 0u) | ((cc & 1u) << 2);\n");
            sp(&c->body, "      uint m = (%s & 0xFu) << %du;\n", mask, shift);
            if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = (%s & ~m) | ((pr << %du) & m);\n", d, R(a), shift); }
            sp(&c->body, "    }\n");
            goto p2r_done;
        }
        sp(&c->body, "    { uint pr = 0u;\n");
        for (int i = 0; i < 7; i++) { c->pred_used[i] = 1; sp(&c->body, "      pr |= (p%d ? 1u : 0u) << %du;\n", i, i); }
        sp(&c->body, "      uint m = (%s & 0x7Fu) << %du;\n", mask, shift);
        if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = (%s & ~m) | ((pr << %du) & m);\n", d, R(a), shift); }
        sp(&c->body, "    }\n");
    p2r_done:;
    } else if (OPM(0xe250000000000000ull, 0xfff0000000000020ull)) {  // BRX reg + imm (relative)
        // computed targets can name a scheduling word; execution continues at the next slot (as for BRA)
        int k = 0;
        while (c->structured && k < c->nbrx && c->brx[k].at != pc / 8) k++;
        if (c->structured && k < c->nbrx) {  // (the block's end: struct_blocks branches on brx_t<k>)
            const BrxTab *t = &c->brx[k];
            c->uses_brx_t = true;
            sp(&c->body, "    { uint t = %uu + %s + 0x%08xu; if (((t >> 3) & 3u) == 0u) t += 8u;", pc + 8, R(a), (uint32_t)sbits(w, 20, 24));
            if (t->ahead) {  // 1: no target of the table (the state machine's default: EXIT)
                sp(&c->body, " brx_t%d = (", k);
                for (int j = 0; j < t->n; j++) sp(&c->body, "%st == 0x%xu", j ? " || " : "", t->t[j]);
                sp(&c->body, ") ? t : 1u; }\n");
            } else
                sp(&c->body, " brx_t%d = t; }\n", k);
        } else
        sp(&c->body, "    { uint t = %uu + %s + 0x%08xu; if (((t >> 3) & 3u) == 0u) t += 8u; pc = t; continue; }\n", pc + 8, R(a),
           (uint32_t)sbits(w, 20, 24));
    } else if (OPM(0x50a0000000000000ull, 0xfff8000000000000ull)) {  // CSETP (zero/sign flags only)
        int test = (int)bits(w, 8, 5);
        const char *cond;
        switch (test) {
        case 0: cond = "false"; break;
        case 15: cond = "true"; break;
        case 2: case 10: cond = "ccz"; break;
        case 5: case 13: cond = "!ccz"; break;
        case 1: case 9: cond = "ccs"; break;
        case 6: case 14: cond = "!ccs"; break;
        case 4: case 12: cond = "(!ccz && !ccs)"; break;
        case 3: case 11: cond = "(ccz || ccs)"; break;
        default: cond = "false"; fail(c, "csetp test %d", test);
        }
        c->uses_cc = true;
        int p = (int)bits(w, 3, 3), q = (int)bits(w, 0, 3), bo = (int)bits(w, 45, 2);
        const char *pc_ = P((int)bits(w, 39, 3), bits(w, 42, 1));
        sp(&c->body, "    { bool cmp = %s; bool pp = %s;\n", cond, pc_);
        if (p != PT) { c->pred_used[p] = 1; sp(&c->body, "      p%d = cmp %s pp;\n", p, bool_op(bo)); }
        if (q != PT) { c->pred_used[q] = 1; sp(&c->body, "      p%d = !cmp %s pp;\n", q, bool_op(bo)); }
        sp(&c->body, "    }\n");
    } else if (OPM(0x50d8000000000000ull, 0xfff8000000000000ull)) {  // VOTE
        // Ryujinx (MIT, InstVote / InstEmitWarp.cs Vote): mode (48) ALL / ANY / EQ of the source predicate (39, not 42)
        // over the warp into VpDest (45); Rd (0-7) gets the warp's ballot. A Maxwell warp is 32 threads: on any host
        // subgroup size the warp is this invocation's 32-lane slice of the subgroup ballot (Ryujinx's emulation for
        // subgroups other than 32: ALL = the ballot equals the ballot of true, ANY = not 0, EQ = either or 0). On a
        // 16-lane subgroup (Mali) the slice is the whole subgroup, its upper 16 bits 0.
        int mode = (int)bits(w, 48, 2), vp = (int)bits(w, 45, 3);
        const char *src = P((int)bits(w, 39, 3), bits(w, 42, 1));
        if (!c->glsl) fail(c, "vote: GLSL only");
        else if (!(maxwell_subgroup_vote_stages & (1u << c->stage))) fail(c, "vote: no subgroup vote and ballot in this stage");
        else if (mode == 3) fail(c, "vote mode 3");
        else {
            c->uses_ballot = true;
            sp(&c->body, "    { uint vi_ = gl_SubgroupInvocationID >> 5u; uint vb_ = subgroupBallot(%s)[vi_];\n", src);
            if (vp != PT) {
                const char *all = "vb_ == subgroupBallot(true)[vi_]";
                c->pred_used[vp] = 1;
                if (mode == 0) sp(&c->body, "      p%d = %s;\n", vp, all);
                else if (mode == 1) sp(&c->body, "      p%d = vb_ != 0u;\n", vp);
                else sp(&c->body, "      p%d = %s || vb_ == 0u;\n", vp, all);
            }
            if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = vb_;\n", d); }
            sp(&c->body, "    }\n");
        }
    } else if (OPM(0x50e0000000000000ull, 0xfff8000000000000ull)) {  // VOTE.VTG
        // A vertex-stage vote hint (modes R / A / RA, a 24-bit immediate): no register or predicate result. Ryujinx's
        // decoder (MIT, Instructions/InstEmit.cs Votevtg) emits nothing for it either.
    } else if (OPM(0x5098000000000000ull, 0xfff8000000000000ull)) {  // CSET
        fail(c, "cset");
    } else if (OPM(0xef48000000000000ull, 0xfff8000000000000ull) || OPM(0xef58000000000000ull, 0xfff8000000000000ull)) {  // LDS / STS
        // workgroup shared memory as a word array (byte / short accesses within a word), sized by smem_size; the
        // encoding as Ryujinx's InstLds / InstSts (MIT): Rd 0, Ra 8, imm24 20 (bytes, signed), size 48 (as LDL)
        bool store = bits(w, 52, 1);
        int size = (int)bits(w, 48, 3);
        int32_t off = (int32_t)sbits(w, 20, 24);
        int m = c->smem_words - 1;
        if (!c->glsl || c->stage != STAGE_COMPUTE || c->smem_words <= 0) {
            fail(c, "%s outside GLSL compute at %#x", store ? "STS" : "LDS", pc);
        } else {
            c->uses_shared = true;
            char addr[128];
            if (a == RZ) sprintf(addr, "%du", off);
            else sprintf(addr, "(%s + %du)", R(a), (uint32_t)off);
            int nw = size == 5 ? 2 : size >= 6 ? 4 : 1;
            sp(&c->body, "    { uint sa = %s;\n", addr);
            if (!store) {
                if (size < 4) {
                    static const char *const ext[] = {"(v >> sh) & 0xFFu", "uint(int(char((v >> sh) & 0xFFu)))", "(v >> sh) & 0xFFFFu",
                                                      "uint(int(short((v >> sh) & 0xFFFFu)))"};
                    if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      uint v = smem[(sa >> 2) & %du]; uint sh = (sa & 3u) * 8u; r%d = %s;\n", m, d, ext[size]); }
                } else {
                    for (int k = 0; k < nw; k++)
                        if (d != RZ && d + k < RZ) { c->reg_used[d + k] = 1; sp(&c->body, "      r%d = smem[((sa >> 2) + %du) & %du];\n", d + k, k, m); }
                }
            } else {
                if (size < 4) {
                    uint32_t bm = size < 2 ? 0xFFu : 0xFFFFu;
                    // (a sub-word store is a read-modify-write of its word: atomic, as neighbouring lanes may share it)
                    sp(&c->body, "      uint sh = (sa & 3u) * 8u; uint i = (sa >> 2) & %du; atomicAnd(smem[i], ~(0x%xu << sh)); atomicOr(smem[i], (%s & 0x%xu) << sh);\n",
                       m, bm, R(d), bm);
                } else {
                    for (int k = 0; k < nw; k++)
                        sp(&c->body, "      smem[((sa >> 2) + %du) & %du] = %s;\n", k, m, R(d == RZ ? RZ : d + k));
                }
            }
            sp(&c->body, "    }\n");
        }
    } else if (OPM(0xec00000000000000ull, 0xff00000000000000ull)) {  // ATOMS
        // shared memory atomics; fields as Ryujinx's InstAtoms (MIT): Rd 0, Ra 8, Rb 20, size 28 (U32 S32 U64 S64),
        // imm22 30 (words), op 52 (ADD MIN MAX INC DEC AND OR XOR EXCH); word = (Ra >> 2) + imm22
        int asz = (int)bits(w, 28, 2), aop = (int)bits(w, 52, 4), b = (int)bits(w, 20, 8);
        int32_t woff = (int32_t)sbits(w, 30, 22);
        int m = c->smem_words - 1;
        if (!c->glsl || c->stage != STAGE_COMPUTE || c->smem_words <= 0) fail(c, "ATOMS outside GLSL compute at %#x", pc);
        else if (asz >= 2) fail(c, "ATOMS 64-bit at %#x", pc);
        else if (aop > 8) fail(c, "ATOMS op %d at %#x", aop, pc);
        else {
            c->uses_shared = true;
            char idx[160];
            if (a == RZ) sprintf(idx, "%du", (uint32_t)woff & (uint32_t)m);
            else sprintf(idx, "(((%s >> 2u) + %du) & %du)", R(a), (uint32_t)woff, m);
            const char *bv = R(b);
            char res[512];
            bool sgn = asz == 1;
            if (aop == 1 || aop == 2) {
                if (!sgn) sprintf(res, "%s(smem[%s], %s)", aop == 1 ? "atomicMin" : "atomicMax", idx, bv);
                else res[0] = 0;  // (signed: a compare-and-swap loop below)
            } else if (aop == 0) sprintf(res, "atomicAdd(smem[%s], %s)", idx, bv);
            else if (aop == 5) sprintf(res, "atomicAnd(smem[%s], %s)", idx, bv);
            else if (aop == 6) sprintf(res, "atomicOr(smem[%s], %s)", idx, bv);
            else if (aop == 7) sprintf(res, "atomicXor(smem[%s], %s)", idx, bv);
            else if (aop == 8) sprintf(res, "atomicExchange(smem[%s], %s)", idx, bv);
            else res[0] = 0;  // INC / DEC: the loop
            sp(&c->body, "    {\n");
            if (res[0]) sp(&c->body, "      uint ao = %s;\n", res);
            else {
                // INC: old >= b ? 0 : old + 1; DEC: old == 0 || old > b ? b : old - 1 (PTX atom.inc / atom.dec);
                // signed MIN / MAX
                const char *nv = aop == 3 ? "(o >= bv ? 0u : o + 1u)" : aop == 4 ? "((o == 0u || o > bv) ? bv : o - 1u)"
                                 : aop == 1 ? "uint(min(int(o), int(bv)))" : "uint(max(int(o), int(bv)))";
                sp(&c->body, "      uint bv = %s, ao = smem[%s];\n", bv, idx);
                sp(&c->body, "      for (;;) { uint o = ao; ao = atomicCompSwap(smem[%s], o, %s); if (ao == o) break; }\n", idx, nv);
            }
            if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = ao;\n", d); }
            sp(&c->body, "    }\n");
        }
    } else if (OPM(0x3a00000000000000ull, 0xfe00000000000000ull)) {  // VMNMX
        emit_vmnmx(c, w, d, a);
    } else if (OPM(0xebf8000000000000ull, 0xfff8000000000000ull) || OPM(0xed00000000000000ull, 0xff00000000000000ull)) {  // RED, ATOM
        emit_gatomic(c, w);
    } else if (OPM(0xeb20000000000000ull, 0xffe0000000000000ull)) {  // SUST.B, SUST, SUST.D.B, SUST.D
        emit_sust(c, w);
    } else if (OPM(0xf0a8000000000000ull, 0xfff8000000000000ull)) {  // BAR
        if (!c->glsl) sp(&c->body, "    threadgroup_barrier(mem_flags::mem_threadgroup);\n");
        else if (c->stage == STAGE_COMPUTE) sp(&c->body, "    barrier();\n");
        else sp(&c->body, "    /* bar */\n");  // GLSL barrier() is compute / tessellation only
    } else {
        fail(c, "unknown instruction %016llx at %#x", (unsigned long long)w, pc);
    }
    (void)op13;
    if (c->cc_capture) {  // the flags from the value the handler wrote (set_reg)
        c->cc_capture = false;
        int k = cc_writers[ccw].kind;
        bool fl = k == CCK_FLOAT || (k == CCK_FSET && bits(w, 52, 1)) || (k == CCK_ISET && bits(w, 44, 1));
        if (!c->cc_captured) fail(c, "%s.CC: no result to set the flags from", cc_writers[ccw].name);
        else if (fl) sp(&c->body, "    ccz = as_type<float>(ccv) == 0.0f; ccs = as_type<float>(ccv) < 0.0f;\n");
        else sp(&c->body, c->cc_ext ? "    ccz = ccv == 0u && ccz; ccs = int(ccv) < 0;\n" : "    ccz = ccv == 0u; ccs = int(ccv) < 0;\n");
        c->uses_cc = true;
    }
    if (guarded) sp(&c->body, "  }\n");
}

// ------------------------------------------------------------------ program assembly
static bool is_branch_target_op(uint64_t w) {
    return ((w & 0xfff0000000000020ull) == 0xe240000000000000ull);
}

// ------------------------------------------------------------------ GLSL output
static bool id_start(char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; }
static bool id_char(char ch) { return id_start(ch) || (ch >= '0' && ch <= '9'); }

// MSL-spelled instruction body -> GLSL (token-aware; comments and numbers are copied as they are).
static void glsl_rewrite(Ctx *c, Str *o, const char *src) {
    static const char *const map[][2] = {
        {"float2", "vec2"}, {"float3", "vec3"}, {"float4", "vec4"}, {"int2", "ivec2"}, {"int3", "ivec3"},
        {"int4", "ivec4"}, {"uint2", "uvec2"}, {"uint3", "uvec3"}, {"uint4", "uvec4"}, {"bool2", "bvec2"},
        {"ulong", "uint64_t"}, {"long", "int64_t"}, {"rsqrt", "inversesqrt"}, {"rint", "roundEven"},
        {"front_facing", "gl_FrontFacing"}, {"point_coord", "gl_PointCoord"}, {"lane", "gl_SubgroupInvocationID"},
        {"sample_id", "uint(gl_SampleID)"}, {"sample_mask", "uint(gl_SampleMaskIn[0])"},
        {"vid", "uint(gl_VertexIndex)"}, {"iid", "uint(gl_InstanceIndex)"},
    };
    const char *p = src;
    while (*p) {
        if (p[0] == '/' && p[1] == '*') {
            const char *e = strstr(p + 2, "*/");
            e = e ? e + 2 : p + strlen(p);
            sp(o, "%.*s", (int)(e - p), p);
            p = e;
            continue;
        }
        if (p[0] == '/' && p[1] == '/') {
            const char *e = strchr(p, '\n');
            if (!e) e = p + strlen(p);
            sp(o, "%.*s", (int)(e - p), p);
            p = e;
            continue;
        }
        if (*p >= '0' && *p <= '9') {  // number (0x..u, 1.0f, ...)
            const char *e = p;
            while (id_char(*e) || *e == '.') e++;
            sp(o, "%.*s", (int)(e - p), p);
            p = e;
            continue;
        }
        if (!id_start(*p)) { sp(o, "%c", *p); p++; continue; }
        const char *e = p;
        while (id_char(*e)) e++;
        int n = (int)(e - p);
        char id[64];
        if (n >= (int)sizeof id || (p > src && p[-1] == '.')) {  // member / swizzle
            sp(o, "%.*s", n, p);
            p = e;
            continue;
        }
        memcpy(id, p, n);
        id[n] = 0;
        p = e;
        if (!strcmp(id, "lane") && c->stage == STAGE_FRAGMENT && maxwell_glsl_quad_deriv) {
            sp(o, "uint((int(gl_FragCoord.x) & 1) | ((int(gl_FragCoord.y) & 1) << 1))");   // the place in the 2x2 quad
            continue;
        }
        if (!strcmp(id, "as_type") && *p == '<') {
            const char *gt = strchr(p, '>');
            if (!gt) { fail(c, "glsl: bad as_type"); return; }
            int tn = (int)(gt - p - 1);
            if (tn == 5 && !strncmp(p + 1, "float", 5)) sp(o, "as_f");
            else if (tn == 4 && !strncmp(p + 1, "uint", 4)) sp(o, "as_u");
            else if (tn == 3 && !strncmp(p + 1, "int", 3)) sp(o, "as_i");
            else if (tn == 5 && !strncmp(p + 1, "half2", 5)) sp(o, "unpack_h2");
            else { fail(c, "glsl: as_type<%.*s>", tn, p + 1); return; }
            p = gt + 1;
            continue;
        }
        if ((!strcmp(id, "in") || !strcmp(id, "out")) && *p == '.') {  // stage I/O struct members
            const char *m = p + 1, *me = m;
            while (id_char(*me)) me++;
            char mem[32];
            snprintf(mem, sizeof mem, "%.*s", (int)(me - m), m);
            if (!strcmp(mem, "pos")) sp(o, c->stage == STAGE_FRAGMENT ? "gl_FragCoord" : "gl_Position");
            else if (!strcmp(mem, "psize")) sp(o, "gl_PointSize");
            else sp(o, "%s", mem);  // a<i> (vertex input), v<i> (varying)
            p = me;
            continue;
        }
        if ((!strcmp(id, "char") || !strcmp(id, "short")) && *p == '(') { sp(o, id[0] == 'c' ? "sx8" : "sx16"); continue; }
        if (!strcmp(id, "tid") || !strcmp(id, "ctaid")) {
            sp(o, c->stage != STAGE_COMPUTE ? "uvec3(0u)" : id[0] == 't' ? "gl_LocalInvocationID" : "gl_WorkGroupID");
            continue;
        }
        if (id[0] == 'r' && n > 1 && n < 6) {  // registers beyond r255 (RZ) come from out-of-range encodings
            bool num = true;
            for (int i = 1; i < n; i++) num = num && id[i] >= '0' && id[i] <= '9';
            if (num && atoi(id + 1) > 255) { fail(c, "register %s out of range", id); return; }
        }
        const char *rep = id;
        for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
            if (!strcmp(id, map[i][0])) { rep = map[i][1]; break; }
        sp(o, "%s", rep);
    }
}

static const char glsl_prelude[] =
    "#version 460\n"
    "#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require\n"
    "#extension GL_KHR_shader_subgroup_basic : require\n"
    "#extension GL_KHR_shader_subgroup_shuffle : require\n"
    "#extension GL_KHR_shader_subgroup_shuffle_relative : require\n"
    "#extension GL_EXT_texture_shadow_lod : require\n"
    "#define cbr(cb, off) cb[min((off) >> 4, uint(cb.length() - 1))][((off) >> 2) & 3u]\n"
    "uint as_u(float x) { return floatBitsToUint(x); }\n"
    "uint as_u(uint x) { return x; }\n"
    "uint as_u(int x) { return uint(x); }\n"
    "float as_f(uint x) { return uintBitsToFloat(x); }\n"
    "float as_f(int x) { return intBitsToFloat(x); }\n"
    "float as_f(float x) { return x; }\n"
    "int as_i(uint x) { return int(x); }\n"
    "int as_i(float x) { return floatBitsToInt(x); }\n"
    "int sx8(uint v) { return bitfieldExtract(int(v), 0, 8); }\n"
    "int sx8(int v) { return bitfieldExtract(v, 0, 8); }\n"
    "int sx16(uint v) { return bitfieldExtract(int(v), 0, 16); }\n"
    "int sx16(int v) { return bitfieldExtract(v, 0, 16); }\n"
    // MSL semantics: saturate(NaN) = 0, fmin/fmax return the non-NaN operand
    "float saturate(float x) { return isnan(x) ? 0.0f : clamp(x, 0.0f, 1.0f); }\n"
    "vec2 saturate(vec2 x) { return vec2(saturate(x.x), saturate(x.y)); }\n"
    "float fmin(float a, float b) { return isnan(a) ? b : (isnan(b) ? a : min(a, b)); }\n"
    "float fmax(float a, float b) { return isnan(a) ? b : (isnan(b) ? a : max(a, b)); }\n"
    "uint clz(uint v) { return v == 0u ? 32u : uint(31 - findMSB(v)); }\n"
    "uint popcount(uint v) { return uint(bitCount(v)); }\n"
    "uint mulhi(uint a, uint b) { uint hi, lo; umulExtended(a, b, hi, lo); return hi; }\n"
    "int mulhi(int a, int b) { int hi, lo; imulExtended(a, b, hi, lo); return hi; }\n"
    "uint bfe_u(uint v, uint ctl) { uint pos = ctl & 0xFFu, len = (ctl >> 8) & 0xFFu; if (len == 0u) return 0u; if (pos >= 32u) return 0u; return bitfieldExtract(v, int(pos), int(min(len, 32u - pos))); }\n"
    "uint bfe_s(uint v, uint ctl) { uint pos = ctl & 0xFFu, len = (ctl >> 8) & 0xFFu; if (len == 0u) return 0u; if (pos >= 32u) return (int(v) < 0) ? 0xFFFFFFFFu : 0u; return uint(bitfieldExtract(int(v), int(pos), int(min(len, 32u - pos)))); }\n"
    "uint bfi(uint ins, uint ctl, uint base) { uint pos = ctl & 0xFFu, len = (ctl >> 8) & 0xFFu; if (len == 0u || pos >= 32u) return base; return bitfieldInsert(base, ins, int(pos), int(min(len, 32u - pos))); }\n"
    "float fswzadd(float a, float b, uint swz, uint lane) { uint m = (swz >> ((lane & 3u) * 2u)) & 3u; float ma = m == 1u ? -1.0f : (m == 3u ? 0.0f : 1.0f); float mb = m == 2u ? -1.0f : 1.0f; return a * ma + b * mb; }\n"
    "uvec2 rsc(uvec2 c, vec4 s) { return (s.x == 1.0f && s.y == 1.0f) ? c : uvec2(floor((vec2(c) + 0.5f) * s.xy)); }\n"
    // a scaled texture whose contents occupy its top-left part (Dynamic resolution): sample that part
    "vec2 uvs(vec2 uv, vec4 s) { return (s.z == 1.0f && s.w == 1.0f) ? uv : min(uv, 1.0f) * s.zw; }\n";
// The half <-> float helpers (glsl_finish: glsl_h2f_exact or glsl_h2f_native, then glsl_prelude_half).
// Half -> float in vertex (and other pre-raster) shaders: by bits, not unpackHalf2x16. NVIDIA's driver recognises
// unpacked halves and runs some of the fp32 math after them in native fp16, differently per shader, so a depth
// pre-pass and its colour pass (EQUAL test) placed wind-animated foliage apart: black slashes / flicker (notes/PLAN.md
// 2026-10-08).
static const char glsl_h2f_exact[] =
    "float h2f(uint h) { uint s = (h & 0x8000u) << 16, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;"
    " if (e == 0u) { float d = float(m) * 5.9604644775390625e-8; return s != 0u ? -d : d; }"
    " if (e == 31u) return uintBitsToFloat(s | 0x7F800000u | (m << 13));"
    " return uintBitsToFloat(s | ((e + 112u) << 23) | (m << 13)); }\n"
    "vec2 unpack_h2(uint v) { return vec2(h2f(v & 0xFFFFu), h2f(v >> 16)); }\n";
// ... and in fragment / compute shaders the native conversion: positions don't depend on them, and the by-bits
// version (~12 integer ops and two branches per half) was half of the main lighting pass's GPU time on an Intel UHD
// 770 and a third on an RTX 3080 Ti (the game's shaders use packed halves heavily). NXGLUE_DEBUG_FEATURE=exact_h2f=1: by bits
// in every stage.
static const char glsl_h2f_native[] =
    "float h2f(uint h) { return unpackHalf2x16(h).x; }\n"
    "vec2 unpack_h2(uint v) { return unpackHalf2x16(v); }\n";
static const char glsl_prelude_half[] =
    "vec2 hx(uint v, uint swz) { if (swz == 1u) return vec2(uintBitsToFloat(v)); vec2 h = unpack_h2(v); return swz == 2u ? h.xx : (swz == 3u ? h.yy : h); }\n"
    "uint hpack(vec2 r, uint merge, uint old) { if (merge == 1u) return floatBitsToUint(r.x); uint lo = packHalf2x16(vec2(r.x, 0.0f)), hi = packHalf2x16(vec2(r.y, 0.0f)); if (merge == 2u) return (old & 0xFFFF0000u) | lo; if (merge == 3u) return (old & 0xFFFFu) | (hi << 16); return lo | (hi << 16); }\n"
    "uint prmt(uint a, uint b, uint sel) { uint r = 0u; for (uint i = 0u; i < 4u; i++) { uint s = (sel >> (i * 4u)) & 7u; uint bt = s < 4u ? (a >> (s * 8u)) & 0xFFu : (b >> ((s - 4u) * 8u)) & 0xFFu; r |= bt << (i * 8u); } return r; }\n";

static const char *glsl_sampler_type(const ShaderTexture *t) {
    static const char *const names[][2] = {
        {"sampler1D", "sampler1DShadow"}, {"sampler2D", "sampler2DShadow"}, {"sampler3D", "sampler3D"},
        {"samplerCube", "samplerCubeShadow"}, {"sampler2DArray", "sampler2DArrayShadow"},
        {"samplerCubeArray", "samplerCubeArrayShadow"}, {"sampler1DArray", "sampler1DArrayShadow"}};
    static const char *const unames[] = {"usampler1D", "usampler2D", "usampler3D", "usamplerCube", "usampler2DArray",
                                         "usamplerCubeArray", "usampler1DArray"};
    if (t->type == TEXTYPE_2D_MS) return t->stencil ? "usampler2DMS" : "sampler2DMS";
    int ty = t->type <= TEXTYPE_1D_ARRAY ? t->type : TEXTYPE_2D;
    if (t->stencil) return unames[ty];
    return names[ty][t->shadow ? 1 : 0];
}

// (GLSL fragment, lazy heap chunks) Early depth / stencil tests for a shader that counts chunk misses (GMiss atomics):
// only where the tests' outcome can't depend on the shader - no discard, no depth output (a sample mask output
// isn't translated) - and the shader has no side effect of its own (stores), so whether a hidden fragment runs it is
// not observable. (Alpha to
// coverage with early tests would write depth for samples it drops: the renderer uses this shader's module without
// the execution mode for those pipelines, vulkan/exec.c fs_late.)
static bool glsl_alpha_test(const Ctx *c);
static bool glsl_early_tests(const Ctx *c) {
    return c->glsl && c->stage == STAGE_FRAGMENT && c->info->uses_gmem && maxwell_gmem_chunk_shift && maxwell_gmem_lazy &&
           !maxwell_gmem_fs_miss && !c->info->uses_discard && !c->omap_depth && !c->uses_gmem_store && !glsl_alpha_test(c);
}

// (GLSL fragment) NVN's alpha test (ShaderKey.alpha_func), which Vulkan doesn't have: after the colour outputs are
// written, a fragment whose colour target 0 alpha fails the test against aref.x is discarded, as the console's
// fixed-function test drops it (no colour, depth or stencil write). Only for a float target 0 whose alpha the shader
// writes. ui2d's alpha-compare animations use it: One game's title dot wipe (TitleLogo PicWipe00/01) is a
// threshold falling over a dot-pattern texture (2026-11-11: without it the wipe never showed).
static bool glsl_alpha_test(const Ctx *c) {
    const ShaderKey *k = c->key;
    return c->glsl && c->stage == STAGE_FRAGMENT && k && k->alpha_func >= 1 && k->alpha_func <= 7 && (k->rt_kind[0] == 0 || k->rt_kind[0] == 3 || k->rt_kind[0] == 4) &&
           (c->omap_target & 0x8);
}

// Declarations + entry point around the (rewritten) body; mirrors the MSL assembly in maxwell_translate.
// NXGLUE_DEBUG_FEATURE=push_cb=1 (vertex and fragment): the constant buffer words read most (statically indexed, cbufs 3+: the
// game's own) move into push constants: fast uniform registers instead of a uniform buffer load each (Mesa's PanVK
// keeps no uniform buffer words in fast uniforms; ARM's driver promotes them itself). A read's weight is how often it
// may run: x8 per enclosing loop, x1/2 per enclosing if / else (predicated instructions included). The vertex shader
// takes up to 16 words from push offset 0, the fragment shader the rest of the 64 (PanVK's 256 bytes) after it: the
// caller sets maxwell_push_base / maxwell_push_cap around each translation.
uint32_t maxwell_push_base, maxwell_push_cap = 64;
static void push_promote(Ctx *c, Str *body) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:push_cb"); on = e ? atoi(e) != 0 : maxwell_glsl_push; }
    if (!on || (c->stage != STAGE_FRAGMENT && c->stage != STAGE_VERTEX) || !body->buf ||
        (maxwell_gmem_lazy && c->info->uses_gmem)) return;
    // NXGLUE_DEBUG_FEATURE=push_vs=0: none in vertex shaders (an A/B of the vertex words: the fragment budget stays 48 words)
    static int vs_on = -1;
    if (vs_on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:push_vs"); vs_on = !e || atoi(e); }
    if (c->stage == STAGE_VERTEX && !vs_on) return;
    int vs_cap = (int)maxwell_push_cap < 32 ? (int)maxwell_push_cap / 2 : 16;  // (the vertex shader's share of the budget)
    int cap = c->stage == STAGE_VERTEX ? vs_cap : (int)maxwell_push_cap - (vs_on ? (int)maxwell_push_base / 4 : vs_cap);
    if (cap > 64) cap = 64;
    if (cap <= 0) return;
    enum { MAXW = 512, MAXD = 64 };
    typedef struct { uint8_t cb; uint16_t off; double w; } PushWord;
    PushWord words[MAXW];
    char scope[MAXD];  // 'l' loop, 'c' if / else, '-' other
    int nw = 0, nd = 0, loops = 0, conds = 0;
    const char *b = body->buf, *line = b;
    for (const char *p = b; *p; p++) {
        if (*p == '\n') line = p + 1;
        if (*p == '{') {
            char k = '-';
            const char *q = p;  // (what opens it: "do {", "if (...) {", "else {")
            while (q > line && (q[-1] == ' ')) q--;
            if (q - line >= 2 && !strncmp(q - 2, "do", 2)) k = 'l';
            else if (strstr(line, "if (") && strstr(line, "if (") < p) k = 'c';
            else if (q - line >= 4 && !strncmp(q - 4, "else", 4)) k = 'c';
            if (nd < MAXD) scope[nd] = k;
            nd++;
            if (k == 'l') loops++; else if (k == 'c') conds++;
            continue;
        }
        if (*p == '}') {
            if (nd > 0) { nd--; if (nd < MAXD) { if (scope[nd] == 'l') loops--; else if (scope[nd] == 'c') conds--; } }
            continue;
        }
        int cb, row, col, len = 0;
        if (p[0] == 'c' && p[1] == 'b' && (p == b || !((p[-1] >= 'a' && p[-1] <= 'z') || (p[-1] >= '0' && p[-1] <= '9') || p[-1] == '_')) &&
            sscanf(p, "cb%d[%d][%d]%n", &cb, &row, &col, &len) == 3 && len && cb >= 3 && cb < 18 && col < 4 && row < 4096) {
            uint16_t off = (uint16_t)(row * 16 + col * 4);
            double w = 1;
            for (int d = 0; d < loops && d < 6; d++) w *= 8;
            for (int d = 0; d < conds && d < 6; d++) w *= 0.5;
            int i = 0;
            while (i < nw && !(words[i].cb == cb && words[i].off == off)) i++;
            if (i == nw && nw < MAXW) words[nw++] = (PushWord){(uint8_t)cb, off, 0};
            if (i < nw) words[i].w += w;
            p += len - 1;
        }
    }
    if (!nw) return;
    for (int i = 1; i < nw; i++)  // (by weight, heaviest first)
        for (int j = i; j > 0 && words[j].w > words[j - 1].w; j--) { PushWord t = words[j]; words[j] = words[j - 1]; words[j - 1] = t; }
    int n = nw < cap ? nw : cap;
    Str o = {0};
    for (const char *p = b; *p;) {
        int cb, row, col, len = 0, k = -1;
        if (p[0] == 'c' && p[1] == 'b' && (p == b || !((p[-1] >= 'a' && p[-1] <= 'z') || (p[-1] >= '0' && p[-1] <= '9') || p[-1] == '_')) &&
            sscanf(p, "cb%d[%d][%d]%n", &cb, &row, &col, &len) == 3 && len) {
            for (int i = 0; i < n; i++) if (words[i].cb == cb && words[i].off == row * 16 + col * 4) { k = i; break; }
        }
        if (k >= 0) { sp(&o, "pcw[%d]", k); p += len; }
        else { sp(&o, "%c", *p); p++; }
    }
    free(body->buf);
    *body = o;
    c->info->npush = (uint8_t)n;
    c->info->push_base = c->stage == STAGE_VERTEX ? 0 : (uint16_t)maxwell_push_base;
    for (int i = 0; i < n; i++) c->info->push_cb[i] = words[i].cb, c->info->push_off[i] = words[i].off;
}

// NXGLUE_DEBUG_FEATURE=sink_tex=1 (GLSL): texture fetches moved down to just before their results are first used. NVIDIA's
// compiler issues them early (its latency hiding), so their results stay live for most of the shader: in the lights'
// shaders 12-20 registers across ~1500 lines, which keeps them at 64 registers / one thread on Mali (which hides
// latency with threads). GPU compilers don't move them themselves: an implicit-LOD texture() needs uniform control flow.
// So a fetch moves only within its own scope (never into or out of an if / loop: the same uniformity), past units
// (statements, or whole nested if / else / do blocks) that neither read nor write its results nor write its inputs,
// and never past a discard, break / continue, an image / global memory store or an atomic.
typedef struct { int first, last; } TexUnit;  // lines [first, last]
static bool unit_touches(char **ln, TexUnit u, const char *name) {  // name as a whole token
    size_t n = strlen(name);
    for (int i = u.first; i <= u.last; i++)
        for (const char *p = strstr(ln[i], name); p; p = strstr(p + 1, name)) {
            char a = p > ln[i] ? p[-1] : ' ', z = p[n];
            if (!((a >= 'a' && a <= 'z') || (a >= 'A' && a <= 'Z') || (a >= '0' && a <= '9') || a == '_') &&
                !((z >= 'a' && z <= 'z') || (z >= 'A' && z <= 'Z') || (z >= '0' && z <= '9') || z == '_')) return true;
        }
    return false;
}
static bool unit_writes(char **ln, TexUnit u, const char *name) {  // "name =" (not ==, <=, >=, !=)
    size_t n = strlen(name);
    for (int i = u.first; i <= u.last; i++)
        for (const char *p = strstr(ln[i], name); p; p = strstr(p + 1, name)) {
            char a = p > ln[i] ? p[-1] : ' ';
            if ((a >= 'a' && a <= 'z') || (a >= '0' && a <= '9') || a == '_') continue;
            const char *q = p + n;
            if (*q >= '0' && *q <= '9') continue;
            while (*q == ' ') q++;
            if (q[0] == '=' && q[1] != '=') return true;
            if ((q[0] == '+' || q[0] == '-' || q[0] == '*' || q[0] == '/' || q[0] == '|' || q[0] == '&' || q[0] == '^') && q[1] == '=') return true;
            if ((q[0] == '+' && q[1] == '+') || (q[0] == '-' && q[1] == '-')) return true;
        }
    return false;
}
static bool unit_has(char **ln, TexUnit u, const char *s) {
    for (int i = u.first; i <= u.last; i++) if (strstr(ln[i], s)) return true;
    return false;
}
static bool unit_barrier(char **ln, TexUnit u) {
    return unit_has(ln, u, "discard") || unit_has(ln, u, "break;") || unit_has(ln, u, "continue;") ||
           unit_has(ln, u, "imageStore") || unit_has(ln, u, "atomic") || unit_has(ln, u, "gmem_.w[") ||
           unit_has(ln, u, "gfast_") || unit_has(ln, u, "barrier(") || unit_has(ln, u, "return") ||
           unit_has(ln, u, "case ") || unit_has(ln, u, "default:") || unit_has(ln, u, "pc = ") || unit_has(ln, u, "exit_now");
}
static bool unit_is_tex(char **ln, TexUnit u) {  // a fetch and the register copies of its result: "{ vec4 t = texture...; rN = ...; }"
    const char *s = ln[u.first];
    while (*s == ' ') s++;
    return s[0] == '{' && (strstr(s, "texture") || strstr(s, "texelFetch")) && !unit_has(ln, u, "if (");
}
// The registers / predicates a unit names (r0..r255, p0..p6): bits
static void unit_names(char **ln, TexUnit u, uint8_t *regs, uint8_t *preds, bool writes_only) {
    char nm[8];
    for (int r = 0; r < 256; r++) {
        snprintf(nm, sizeof nm, "r%d", r);
        if (writes_only ? unit_writes(ln, u, nm) : unit_touches(ln, u, nm)) regs[r] = 1;
    }
    for (int k = 0; k < 7; k++) {
        snprintf(nm, sizeof nm, "p%d", k);
        if (writes_only ? unit_writes(ln, u, nm) : unit_touches(ln, u, nm)) preds[k] = 1;
    }
}
static bool units_conflict(char **ln, TexUnit tex, TexUnit v) {
    uint8_t tw[256] = {0}, twp[8] = {0}, tr[256] = {0}, trp[8] = {0}, vw[256] = {0}, vwp[8] = {0}, vr[256] = {0}, vrp[8] = {0};
    unit_names(ln, tex, tw, twp, true);   // its results
    unit_names(ln, tex, tr, trp, false);  // everything it names (its inputs too)
    unit_names(ln, v, vw, vwp, true);
    unit_names(ln, v, vr, vrp, false);
    for (int r = 0; r < 256; r++) if ((tw[r] && vr[r]) || (tr[r] && vw[r])) return true;
    for (int k = 0; k < 7; k++) if ((twp[k] && vrp[k]) || (trp[k] && vwp[k])) return true;
    return false;
}
static int tex_units(char **ln, int from, int to, TexUnit *u, int max) {  // the units of lines [from, to) at one depth
    int n = 0;
    for (int i = from; i < to && n < max;) {
        int bal = 0, j = i;
        for (;;) {
            for (const char *p = ln[j]; *p; p++) bal += *p == '{' ? 1 : *p == '}' ? -1 : 0;
            if (bal <= 0 || j + 1 >= to) break;
            j++;
        }
        u[n++] = (TexUnit){i, j};
        i = j + 1;
    }
    return n;
}
static int tex_sunk, tex_copied;
typedef struct { char **ln; int n, cap; } Lines;  // (the body's lines while sinking: the copies insert lines)
static int dest_count(char **ln, TexUnit u) {  // its result registers ("rN = as_u(t[..])")
    int n = 0;
    for (int i = u.first; i <= u.last; i++) for (const char *p = ln[i]; (p = strstr(p, "= as_u(t[")); p++) n++;
    return n;
}
// The registers the fetch line (its first) reads: copied into fresh variables at the fetch's place, so writes to them
// later don't hold the fetch there. Done when its results are as many registers as its inputs or more (else the copies
// would keep more alive than the results did).
static int fetch_inputs(const char *f, int *regs, int max) {  // the registers a fetch line reads
    int nr = 0;
    for (const char *p = f; *p && nr < max; p++) {
        if (p[0] != 'r' || !(p[1] >= '0' && p[1] <= '9')) continue;
        if (p > f && ((p[-1] >= 'a' && p[-1] <= 'z') || (p[-1] >= '0' && p[-1] <= '9') || p[-1] == '_')) continue;
        int r = atoi(p + 1), k = 0;
        while (k < nr && regs[k] != r) k++;
        if (k == nr) regs[nr++] = r;
    }
    return nr;
}
static bool holds_results(char **ln, TexUnit tex, TexUnit v) {  // v reads or writes one of tex's results
    for (int i = tex.first; i <= tex.last; i++)
        for (const char *p = ln[i]; (p = strstr(p, "= as_u(t[")); p++) {
            const char *e = p - 1;
            while (e > ln[i] && e[-1] == ' ') e--;
            const char *s = e;
            while (s > ln[i] && ((s[-1] >= '0' && s[-1] <= '9') || s[-1] == 'r')) { s--; if (*s == 'r') break; }
            char nm[8];
            snprintf(nm, sizeof nm, "%.*s", (int)(e - s), s);
            if (nm[0] == 'r' && unit_touches(ln, v, nm)) return true;
        }
    return false;
}
static bool copy_inputs(Lines *L, int at, TexUnit u, int results) {  // only when its results outnumber its inputs
    static int seq;
    char *f = L->ln[u.first];
    int regs[16], nr = 0;
    for (const char *p = f; *p && nr < 16; p++) {
        if (p[0] != 'r' || !(p[1] >= '0' && p[1] <= '9')) continue;
        if (p > f && ((p[-1] >= 'a' && p[-1] <= 'z') || (p[-1] >= '0' && p[-1] <= '9') || p[-1] == '_')) continue;
        int r = atoi(p + 1), k = 0;
        while (k < nr && regs[k] != r) k++;
        if (k == nr) regs[nr++] = r;
    }
    if (!nr || results < nr) return false;
    int id = seq++;
    Str decl = {0}, nf = {0};
    sp(&decl, "    uint");
    for (int k = 0; k < nr; k++) sp(&decl, "%s sc%d_%d = r%d", k ? "," : "", id, regs[k], regs[k]);
    sp(&decl, ";  // (the fetch below moved down: its inputs)");
    for (const char *p = f; *p;) {  // the fetch line, reading the copies
        if (p[0] == 'r' && p[1] >= '0' && p[1] <= '9' && !(p > f && ((p[-1] >= 'a' && p[-1] <= 'z') || (p[-1] >= '0' && p[-1] <= '9') || p[-1] == '_'))) {
            char *e2;
            long r = strtol(p + 1, &e2, 10);
            sp(&nf, "sc%d_%ld", id, r);
            p = e2;
        } else { sp(&nf, "%c", *p); p++; }
    }
    L->ln[u.first] = nf.buf;  // (leaked with the pass's strings: freed with the body below)
    if (L->n == L->cap) L->ln = realloc(L->ln, (size_t)(L->cap *= 2) * sizeof *L->ln);
    memmove(L->ln + at + 1, L->ln + at, (size_t)(L->n - at) * sizeof *L->ln);
    L->ln[at] = decl.buf;
    L->n++;
    tex_copied++;
    return true;
}
// Inputs of fetch k whose value is a constant set earlier in this scope ("r4 = 0u;", a shadow tap's layer): the
// literal goes into the fetch, so moving it down holds nothing for them.
static int tex_folded;
static void fold_const_inputs(char **ln, TexUnit *u, int k) {
    int regs[16], nr = fetch_inputs(ln[u[k].first], regs, 16);
    for (int x = 0; x < nr; x++) {
        char nm[8], lit[32] = "";
        snprintf(nm, sizeof nm, "r%d", regs[x]);
        for (int j = k - 1; j >= 0; j--) {
            if (unit_barrier(ln, u[j])) break;
            if (!unit_writes(ln, u[j], nm)) continue;
            const char *s = ln[u[j].first];
            while (*s == ' ') s++;
            size_t n = strlen(nm);
            if (u[j].first == u[j].last && !strncmp(s, nm, n) && !strncmp(s + n, " = ", 3)) {
                const char *v = s + n + 3, *e = v;
                if (e[0] == '0' && e[1] == 'x') e += 2;
                while ((*e >= '0' && *e <= '9') || (*e >= 'a' && *e <= 'f')) e++;
                if (e > v && e[0] == 'u' && e[1] == ';' && !e[2] && (size_t)(e - v + 1) < sizeof lit) snprintf(lit, sizeof lit, "%.*s", (int)(e - v + 1), v);
            }
            break;
        }
        if (!lit[0]) continue;
        const char *f = ln[u[k].first];
        Str nf = {0};
        for (const char *p = f; *p;) {
            size_t n = strlen(nm);
            if (!strncmp(p, nm, n) && !(p[n] >= '0' && p[n] <= '9') &&
                !(p > f && ((p[-1] >= 'a' && p[-1] <= 'z') || (p[-1] >= '0' && p[-1] <= '9') || p[-1] == '_'))) {
                sp(&nf, "%s", lit); p += n;
            } else { sp(&nf, "%c", *p); p++; }
        }
        ln[u[k].first] = nf.buf;  // (kept, like the copies)
        tex_folded++;
    }
}
static void sink_scope(Lines *L, int from, int *to) {
    enum { MAXU = 4096 };
    TexUnit *u = malloc(MAXU * sizeof *u);
    int n = tex_units(L->ln, from, *to, u, MAXU);
    for (int k = 0; k < n; k++)  // (nested blocks first: their own scopes)
        if (u[k].last > u[k].first && !unit_is_tex(L->ln, u[k])) {
            int end = u[k].last, before = L->n;
            sink_scope(L, u[k].first + 1, &end);
            int grew = L->n - before;
            if (grew) { *to += grew; n = tex_units(L->ln, from, *to, u, MAXU); }
        }
    for (int k = n - 2; k >= 0; k--) {  // (from the last: a fetch moved down never passes one still to move)
        if (!unit_is_tex(L->ln, u[k])) continue;
        fold_const_inputs(L->ln, u, k);
        int dst = k;
        while (dst + 1 < n && !unit_barrier(L->ln, u[dst + 1]) && !units_conflict(L->ln, u[k], u[dst + 1])) dst++;
        // held by a write to its inputs (not by its results being used): copy the inputs and try again
        if (dst + 1 < n && !unit_barrier(L->ln, u[dst + 1]) && !unit_is_tex(L->ln, u[dst + 1]) &&
            !holds_results(L->ln, u[k], u[dst + 1]) && copy_inputs(L, u[k].first, u[k], dest_count(L->ln, u[k]))) {
            (*to)++;
            n = tex_units(L->ln, from, *to, u, MAXU);
            k++;  // (the copy line is unit k now, the fetch k + 1)
            dst = k;
            while (dst + 1 < n && !unit_barrier(L->ln, u[dst + 1]) && !units_conflict(L->ln, u[k], u[dst + 1])) dst++;
        }
        if (dst == k) continue;
        int a = u[k].first, mlen = u[k].last - u[k].first + 1, b = u[dst].last;  // (the fetch's lines go after u[k+1..dst])
        char **tmp = malloc((size_t)mlen * sizeof *tmp);
        memcpy(tmp, L->ln + a, (size_t)mlen * sizeof *tmp);
        memmove(L->ln + a, L->ln + a + mlen, (size_t)(b - a - mlen + 1) * sizeof *tmp);
        memcpy(L->ln + b - mlen + 1, tmp, (size_t)mlen * sizeof *tmp);
        free(tmp);
        n = tex_units(L->ln, from, *to, u, MAXU);
        tex_sunk++;
    }
    free(u);
}
static void sink_textures(Ctx *c, Str *body) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:sink_tex"); on = e && atoi(e); }
    if (!on || !body->buf || (c->stage != STAGE_FRAGMENT && c->stage != STAGE_COMPUTE)) return;
    Lines L = {malloc(1024 * sizeof(char *)), 0, 1024};
    for (char *p = body->buf, *e; *p; p = e + 1) {
        e = strchr(p, '\n');
        if (!e) e = p + strlen(p) - 1;
        if (L.n == L.cap) L.ln = realloc(L.ln, (size_t)(L.cap *= 2) * sizeof *L.ln);
        L.ln[L.n++] = p;
        if (e[0] == '\n') e[0] = 0;
        if (!e[1]) break;
    }
    int end = L.n;
    sink_scope(&L, 0, &end);
    Str o = {0};
    for (int i = 0; i < L.n; i++) sp(&o, "%s\n", L.ln[i]);
    free(L.ln);  // (the copies' strings stay allocated: a few per shader)
    free(body->buf);
    *body = o;
}

// NXGLUE_DEBUG_FEATURE=cb_rows=1 (GLSL; test, default 0): constant buffer reads at a register offset whose register is known to be a
// multiple of 16 bytes ("rD = cbr(cbN, (rB) + Ku);", LDC) read whole 16-byte rows, each row once per value of the
// register. cbr() clamps every 32-bit read on its own, so compilers can't see that the reads of one record share rows:
// a light loop reading 31 words of a 144-byte light record issues 31 loads (each with its own clamp). Here each row
// the reads use is loaded once, as one uvec4 with one clamp, at the point the register gets its value (after the
// statement that set it), and the reads take their words from it. NVN's hardware reads constant buffers 16 bytes at a
// time the same way. The row index wraps as the 32-bit address does (a negative record index plus a constant offset:
// (rB + K) >> 4 == ((rB >> 4) + (K >> 4)) mod 2^28 when rB has 4 zero bits). Only exact: the register's low 4 bits are proved zero from the code that set it (a XMAD pair or
// XMAD by an immediate with 4 trailing zero bits, a shift left by >= 4, a copy, a constant), within the region where
// that value holds: facts are dropped for every register written inside a block when the block ends, and for every
// register a loop writes when the loop starts (its back edge). Rows load at the definition, so they are read even on
// paths that don't use them (uniform buffers are read-only and clamped: harmless; the GPU compilers sink loads that
// one branch uses). Reads whose register is not proved aligned are left as they are (NXGLUE_DEBUG_FEATURE=cb_vec4 still groups
// them). Shaders that keep the switch (pc) state machine are skipped.
int gfxhost__mx_cb_rows_default;   // (the device policy row: the mode when NXGLUE_DEBUG_FEATURE=cb_rows is unset; set by vulkan/device.c, Turnip 2)
static int cb_rows_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:cb_rows"); on = e ? atoi(e) : gfxhost__mx_cb_rows_default; if (on < 0) on = 0; }
    return on;
}
static uint64_t cb_rows_reads, cb_rows_rows, cb_rows_shaders;
// writes of whole-token registers rN in a line: bit set in w (256 registers)
static void line_reg_writes(const char *s, uint64_t w[4]) {
    for (const char *p = s; *p; p++) {
        if (*p != 'r' || (p > s && (id_char(p[-1]) || p[-1] == '.'))) continue;
        const char *q = p + 1;
        if (*q < '0' || *q > '9') continue;
        int n = 0;
        while (*q >= '0' && *q <= '9') n = n * 10 + (*q++ - '0');
        if (id_char(*q) || n > 255) continue;
        while (*q == ' ') q++;
        bool wr = (q[0] == '=' && q[1] != '=') ||
                  ((q[0] == '+' || q[0] == '-' || q[0] == '*' || q[0] == '/' || q[0] == '|' || q[0] == '&' || q[0] == '^' || q[0] == '%') && q[1] == '=') ||
                  ((q[0] == '<' && q[1] == '<' && q[2] == '=') || (q[0] == '>' && q[1] == '>' && q[2] == '=')) ||
                  (q[0] == '+' && q[1] == '+') || (q[0] == '-' && q[1] == '-');
        if (wr) w[n >> 6] |= 1ull << (n & 63);
    }
}
static int line_braces(const char *s) { int b = 0; for (; *s; s++) b += *s == '{' ? 1 : *s == '}' ? -1 : 0; return b; }
// trailing zero bits of an immediate written as 0x...u / decimal u (capped at 32)
static int imm_tz(uint64_t v) { if (!v) return 32; int t = 0; while (!(v & 1) && t < 32) v >>= 1, t++; return t; }
// a XMAD block "{ uint xa = (rA >> H) & 0xFFFFu; uint xb = (IMM >> H2) & 0xFFFFu; uint xbu = IMM; / uint prod = xa * xb;
// [prod <<= 16;] / uint cc_ = rC | 0u; / uint res = prod + cc_; / rD = res; / }" over lines [i, e]: the dest and its
// proved trailing zero bits (-1: not this shape)
static int xmad_tz(char **ln, int i, int e, const uint8_t *tz, int *dst) {
    int a, h, h2, cr = -1, d = -1, n = -1, pos = 0, ntz;
    unsigned long long imm, immu;
    const char *s = ln[i];
    while (*s == ' ') s++;
    if (sscanf(s, "{ uint xa = (r%d >> %d) & 0xFFFFu; uint xb = (%llxu >> %d) & 0xFFFFu; uint xbu = %llxu;%n", &a, &h, &imm, &h2, &immu, &n) != 5 ||
        n < 0 || s[n] || a < 0 || a > 255 || (h != 0 && h != 16) || (h2 != 0 && h2 != 16))
        return -1;
    int ta = h == 0 ? (tz[a] > 16 ? 16 : tz[a]) : 0;
    int tb = imm_tz((imm >> h2) & 0xFFFF);
    if (tb > 16) tb = 16;
    ntz = ta + tb;
    bool shl = false, have_cc = false, have_res = false;
    int tcx = 32;
    for (int k = i + 1; k <= e; k++) {
        const char *t = ln[k];
        while (*t == ' ') t++;
        if (!strcmp(t, "uint prod = xa * xb;")) { pos |= 1; continue; }
        if (!strcmp(t, "uint prod = xa * xb; prod <<= 16;")) { pos |= 1; shl = true; continue; }
        if (!strcmp(t, "uint cc_ = 0u;")) { have_cc = true; cr = -2; continue; }
        if (sscanf(t, "uint cc_ = r%d;%n", &cr, &n) == 1 && t[n] == 0 && cr >= 0 && cr <= 255) { have_cc = true; continue; }
        if (sscanf(t, "uint cc_ = r%d + (xbu << 16);%n", &cr, &n) == 1 && t[n] == 0 && cr >= 0 && cr <= 255) {
            have_cc = true;
            tcx = 16 + imm_tz(immu & 0xFFFF);  // (a sum keeps the fewer zero bits of its parts)
            continue;
        }
        if (!strcmp(t, "uint res = prod + cc_;")) { have_res = true; continue; }
        if (sscanf(t, "r%d = res;%n", &d, &n) == 1 && t[n] == 0 && d >= 0 && d <= 255) continue;
        if (!strcmp(t, "}") && k == e) continue;
        return -1;
    }
    if (!(pos & 1) || !have_cc || !have_res || d < 0) return -1;
    if (shl) ntz += 16;
    int tc = cr == -2 ? 32 : tz[cr];
    if (tcx < tc) tc = tcx;
    *dst = d;
    return ntz < tc ? ntz : tc;
}
typedef struct { int cb, base, row, at; char name[24]; } CbRow;
static void cb_rows(Ctx *c, Str *body) {
    if (!cb_rows_on() || !body->buf || !strstr(body->buf, "cbr(") || strstr(body->buf, "switch (pc)")) return;
    Lines L = {malloc(1024 * sizeof(char *)), 0, 1024};
    for (char *p = body->buf, *e; *p; p = e + 1) {
        e = strchr(p, '\n');
        if (!e) e = p + strlen(p) - 1;
        if (L.n == L.cap) L.ln = realloc(L.ln, (size_t)(L.cap *= 2) * sizeof *L.ln);
        L.ln[L.n++] = p;
        if (e[0] == '\n') e[0] = 0;
        if (!e[1]) break;
    }
    // blocks: for each line that opens one (net braces > 0 or "} else {"), the line that closes it
    int *close = malloc((size_t)L.n * sizeof(int)), *stk = malloc(((size_t)L.n + 1) * sizeof(int)), ns = 0;
    for (int i = 0; i < L.n; i++) close[i] = -1;
    for (int i = 0; i < L.n; i++) {
        const char *s = L.ln[i];
        for (const char *p = s; *p; p++) {
            if (*p == '{') stk[ns++] = i;
            else if (*p == '}' && ns) { int o = stk[--ns]; if (close[o] < i) close[o] = i; }
        }
    }
    // the register facts: trailing zero bits now (0: none proved), and where the value was set (the line to insert after)
    uint8_t tz[256] = {0};
    int def[256];
    for (int r = 0; r < 256; r++) def[r] = -1;
    typedef struct { uint8_t tz[256]; int def[256]; int open, close; uint64_t extra[4]; } Frame;
    // (NXGLUE_DEBUG_FEATURE=cb_rows=2: an else arm starts from the facts before its if, not from what the then-arm left; the
    //  then-arm's writes are dropped when the else arm ends instead. The structured printer writes "}" and "else {"
    //  on separate lines.)
    bool else_fix = cb_rows_on() >= 2;
    Frame last_pop;
    uint64_t last_bw[4] = {0};
    int last_pop_line = -10;
    memset(&last_pop, 0, sizeof last_pop);
    Frame *fr = malloc(sizeof(Frame) * 64);
    int nf = 0;
    CbRow *rows = NULL;
    int nrows = 0, caprows = 0;
    char **rep = calloc((size_t)L.n, sizeof *rep);
    char **ins = calloc((size_t)L.n, sizeof *ins);  // (declarations to insert after line i)
    bool fail = false;
    for (int i = 0; i < L.n && !fail; i++) {
        const char *s = L.ln[i];
        const char *t = s;
        while (*t == ' ') t++;
        // a XMAD block: one statement
        int xe = (t[0] == '{' && close[i] > i) ? close[i] : -1, xd = -1, xt = -1;
        if (xe > 0) xt = xmad_tz(L.ln, i, xe, tz, &xd);
        if (xt >= 0) {
            // (registers the block writes: only xd outside its temporaries)
            tz[xd] = (uint8_t)(xt > 32 ? 32 : xt);
            def[xd] = xe;
            i = xe;
            continue;
        }
        // reads in this line (before its own writes: "r4 = cbr(cb10, (r4) + 0u);" reads the old r4)
        if (strstr(s, "cbr(")) {
            Str o = {0};
            const char *p = s;
            bool changed = false;
            while (*p) {
                int cb, b, n = -1;
                unsigned k;
                if (!strncmp(p, "cbr(cb", 6) && sscanf(p, "cbr(cb%d, (r%d) + %uu)%n", &cb, &b, &k, &n) == 3 && n > 0 &&
                    b >= 0 && b < 256 && tz[b] >= 4 && def[b] >= 0 && (k & 3) == 0) {
                    int row = (int)(k >> 4), j = 0;
                    while (j < nrows && !(rows[j].cb == cb && rows[j].base == b && rows[j].row == row && rows[j].at == def[b])) j++;
                    if (j == nrows) {
                        if (nrows == caprows) rows = realloc(rows, (size_t)(caprows = caprows ? caprows * 2 : 32) * sizeof *rows);
                        rows[nrows] = (CbRow){cb, b, row, def[b], ""};
                        snprintf(rows[nrows].name, sizeof rows[nrows].name, "cbq_%d", nrows);
                        Str d = {0};
                        if (ins[def[b]]) sp(&d, "%s", ins[def[b]]);
                        sp(&d, "    uvec4 %s = cb%d[min(((r%d >> 4) + %du) & 0x0FFFFFFFu, uint(cb%d.length() - 1))];\n", rows[nrows].name, cb, b, row, cb);
                        free(ins[def[b]]);
                        ins[def[b]] = d.buf;
                        nrows++;
                        cb_rows_rows++;
                    }
                    sp(&o, "%s[%u]", rows[j].name, (k >> 2) & 3);
                    cb_rows_reads++;
                    changed = true;
                    p += n;
                    continue;
                }
                sp(&o, "%c", *p);
                p++;
            }
            if (changed) rep[i] = o.buf; else free(o.buf);
        }
        // this line's writes (and simple forms that keep alignment)
        uint64_t w[4] = {0};
        line_reg_writes(s, w);
        int d0 = -1, sr = -1, n = -1;
        unsigned long long imm = 0, sh = 0, sh2 = 0;
        int ntz = -1;
        if (sscanf(t, "r%d = r%d;%n", &d0, &sr, &n) == 2 && t[n] == 0 && sr >= 0 && sr < 256) ntz = tz[sr];
        else if (sscanf(t, "r%d = %llxu;%n", &d0, &imm, &n) == 2 && t[n] == 0 && !strncmp(strchr(t, '=') + 2, "0x", 2)) ntz = imm_tz(imm);
        else if (sscanf(t, "r%d = ((%llxu) >= 32u ? 0u : (r%d << (%llxu)));%n", &d0, &sh, &sr, &sh2, &n) == 4 && t[n] == 0 && sh == sh2 &&
                 sr >= 0 && sr < 256 && sh < 32)
            ntz = tz[sr] + (int)sh;
        for (int r = 0; r < 256; r++) if (w[r >> 6] >> (r & 63) & 1) { tz[r] = 0; def[r] = -1; }
        if (ntz >= 0 && d0 >= 0 && d0 < 256) {
            int cw = 0;
            for (int k = 0; k < 4; k++) cw += __builtin_popcountll(w[k]);
            if (cw == 1 && (w[d0 >> 6] >> (d0 & 63) & 1) && line_braces(s) == 0 && !strstr(t, "if") && !strstr(t, "?")) {
                tz[d0] = (uint8_t)(ntz > 32 ? 32 : ntz);
                def[d0] = i;
            } else if (cw == 1 && strstr(t, "?") && sh) {  // (the shift form has its own ?:)
                tz[d0] = (uint8_t)(ntz > 32 ? 32 : ntz);
                def[d0] = i;
            }
        }
        // blocks: entering (push; a loop drops what its body writes: the back edge), leaving (pop; drop what the block wrote)
        int nb = 0;
        for (const char *p = s; *p; p++) {
            if (*p == '}') {
                if (!nf) { fail = true; break; }
                Frame *f = &fr[--nf];
                uint64_t bw[4] = {0};
                for (int k = f->open; k <= i; k++) line_reg_writes(L.ln[k], bw);
                for (int q = 0; q < 4; q++) bw[q] |= f->extra[q];
                memcpy(tz, f->tz, sizeof tz); memcpy(def, f->def, sizeof def);
                for (int r = 0; r < 256; r++) if (bw[r >> 6] >> (r & 63) & 1) { tz[r] = 0; def[r] = -1; }
                last_pop = *f; memcpy(last_bw, bw, sizeof bw); last_pop_line = i;
                nb--;
            } else if (*p == '{') {
                if (nf == 64) { fail = true; break; }
                // "} else {": the else arm starts from the facts before the if (the frame just popped)
                Frame *f = &fr[nf++];
                f->open = i;
                memset(f->extra, 0, sizeof f->extra);
                bool is_else = else_fix && !strncmp(t, "else", 4) && !id_char(t[4]) && last_pop_line == i - 1;
                if (else_fix && !is_else && last_pop_line == i && p > s && strstr(s, "else") && strstr(s, "else") < p) is_else = true;
                if (is_else) {
                    memcpy(tz, last_pop.tz, sizeof tz); memcpy(def, last_pop.def, sizeof def);
                    memcpy(f->extra, last_bw, sizeof f->extra);
                }
                bool loop = strstr(t, "do {") || strstr(t, "for (") || strstr(t, "while (");
                if (loop && close[i] > i) {
                    uint64_t lw[4] = {0};
                    for (int k = i; k <= close[i]; k++) line_reg_writes(L.ln[k], lw);
                    for (int r = 0; r < 256; r++) if (lw[r >> 6] >> (r & 63) & 1) { tz[r] = 0; def[r] = -1; }
                }
                memcpy(f->tz, tz, sizeof tz); memcpy(f->def, def, sizeof def);
                nb++;
            }
        }
        // ("} else {" popped the then-arm with its writes dropped and pushed the else arm from there: the facts the
        //  then-arm dropped stay dropped in the else arm, which is only conservative)
        (void)nb;
    }
    if (fail || !nrows) {
        for (int i = 0; i < L.n; i++) { free(rep[i]); free(ins[i]); }
        // (restore the newlines)
        Str o = {0};
        for (int i = 0; i < L.n; i++) sp(&o, "%s\n", L.ln[i]);
        free(rep); free(ins); free(rows); free(fr); free(close); free(stk); free(L.ln);
        free(body->buf);
        *body = o;
        return;
    }
    cb_rows_shaders++;
    if (gfxhost__env_on("NXGLUE_DEBUG_LOG:cb_rows_stats", 0))
        fprintf(stderr, "[cb_rows] mode %d: shaders %llu, reads rewritten %llu, rows %llu\n", cb_rows_on(), (unsigned long long)cb_rows_shaders,
                (unsigned long long)cb_rows_reads, (unsigned long long)cb_rows_rows);
    Str o = {0};
    for (int i = 0; i < L.n; i++) {
        sp(&o, "%s\n", rep[i] ? rep[i] : L.ln[i]);
        if (ins[i]) sp(&o, "%s", ins[i]);
        free(rep[i]); free(ins[i]);
    }
    free(rep); free(ins); free(rows); free(fr); free(close); free(stk); free(L.ln);
    free(body->buf);
    *body = o;
    (void)c;
}

// Constant buffer reads at a register offset ("rD = cbr(cbN, (rB) + Ku);", from LDC) one 32-bit word at a time:
// ARM's compiler issues a memory load for each (a bone palette in a skinned vertex shader: 36 per vertex; a light
// loop: 31 per light). NVIDIA reads them 16 bytes at a time. Up to four reads of one base into the same 16 bytes
// become one uvec4 load when the base is 16-byte aligned (as these tables are), the word reads otherwise
// (NXGLUE_DEBUG_FEATURE=cb_vec4=1). malioc, G610: the skinned vertex shader's loads 41 -> 14 cycles, the main lit pass 40 -> 32.
static bool parse_cbr(const char *s, int *d, int *cb, int *base, unsigned *k) {
    int n = -1;
    if (sscanf(s, " r%d = cbr(cb%d, (r%d) + %uu);%n", d, cb, base, k, &n) != 4 || n < 0) return false;
    return s[n] == 0 && (*k & 3) == 0;
}
static int cb_vec4_groups;
static void vec_cbr(Ctx *c, Str *body) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:cb_vec4"); on = e && atoi(e); }
    if (!on || !body->buf || !strstr(body->buf, "cbr(")) return;
    (void)c;
    Lines L = {malloc(1024 * sizeof(char *)), 0, 1024};
    for (char *p = body->buf, *e; *p; p = e + 1) {
        e = strchr(p, '\n');
        if (!e) e = p + strlen(p) - 1;
        if (L.n == L.cap) L.ln = realloc(L.ln, (size_t)(L.cap *= 2) * sizeof *L.ln);
        L.ln[L.n++] = p;
        if (e[0] == '\n') e[0] = 0;
        if (!e[1]) break;
    }
    char **rep = calloc((size_t)L.n, sizeof *rep);  // (the merged block, at its first read)
    bool *drop = calloc((size_t)L.n, sizeof *drop);  // (the other reads of a group)
    for (int i = 0; i < L.n; i++) {
        int d0, cb, base; unsigned k0;
        if (drop[i] || !parse_cbr(L.ln[i], &d0, &cb, &base, &k0) || d0 == base) continue;
        int gl[4] = {i}, gd[4] = {d0}, ng = 1;
        unsigned gk[4] = {k0};
        char bn[8];
        snprintf(bn, sizeof bn, "r%d", base);
        for (int j = i + 1; j < L.n && j <= i + 48 && ng < 4; j++) {
            int d, cb2, b2; unsigned k;
            if (parse_cbr(L.ln[j], &d, &cb2, &b2, &k) && cb2 == cb && b2 == base && k / 16 == k0 / 16) {
                bool clash = false;  // (moved up to the first read: nothing between may use or set its register)
                char dn[8];
                snprintf(dn, sizeof dn, "r%d", d);
                for (int x = i + 1; x < j && !clash; x++) if (!drop[x]) clash = unit_touches(L.ln, (TexUnit){x, x}, dn);
                if (clash) break;
                gl[ng] = j, gd[ng] = d, gk[ng] = k, ng++;
                if (d == base) break;  // (the base's last read)
                continue;
            }
            // anything else between: no braces (same block), and it must not set the base. (It may use the group's
            // registers read so far: they are set before it either way. A read moved up past it is checked above.)
            if (strstr(L.ln[j], "case ") || strstr(L.ln[j], "default:")) break;
            int e = j, bal = 0;  // (a whole { ... } block counts as one step: an XMAD's temporaries)
            for (;;) {
                for (const char *q = L.ln[e]; *q; q++) bal += *q == '{' ? 1 : *q == '}' ? -1 : 0;
                if (bal <= 0 || e + 1 >= L.n || e > j + 32) break;
                e++;
            }
            if (bal != 0) break;  // (the end of this block, or a long one)
            TexUnit u = {j, e};
            if (unit_writes(L.ln, u, bn) || unit_has(L.ln, u, "break;") || unit_has(L.ln, u, "continue;") ||
                unit_has(L.ln, u, "return") || unit_has(L.ln, u, "discard") || unit_has(L.ln, u, "pc = ") ||
                unit_has(L.ln, u, "exit_now")) break;
            j = e;
        }
        if (ng < 2) continue;
        Str s = {0};
        const char *ind = L.ln[i];
        int w = 0;
        while (ind[w] == ' ') w++;
        sp(&s, "%.*s{ uint o_ = r%d + %uu; uvec4 q_ = cb%d[min(o_ >> 4, uint(cb%d.length() - 1))];  // (%d constant reads in one)\n",
           w, ind, base, k0 / 16 * 16, cb, cb, ng);
        sp(&s, "%.*s  if ((o_ & 15u) == 0u) {", w, ind);
        for (int g = 0; g < ng; g++) sp(&s, " r%d = q_[%u];", gd[g], (gk[g] >> 2) & 3);
        sp(&s, " } else {");
        for (int g = 0; g < ng; g++) sp(&s, " r%d = cbr(cb%d, (r%d) + %uu);", gd[g], cb, base, gk[g]);
        sp(&s, " }\n%.*s}", w, ind);
        rep[i] = s.buf;
        for (int g = 1; g < ng; g++) drop[gl[g]] = true;
        cb_vec4_groups++;
    }
    Str o = {0};
    for (int i = 0; i < L.n; i++) {
        if (drop[i]) continue;
        sp(&o, "%s\n", rep[i] ? rep[i] : L.ln[i]);
        free(rep[i]);
    }
    free(rep); free(drop); free(L.ln);
    free(body->buf);
    *body = o;
}


// ---- transform feedback (shader.h MaxwellXfb). Each run of buffer words that takes consecutive components of one
// output (gl_Position or a generic output, up to 4) becomes one extra output variable of its own at a location the
// shader doesn't use, decorated XfbBuffer / XfbOffset (XfbStride per buffer): written at the end of main from the
// guest's values, before the clip-space fixups of gl_Position (flip, depth range), so the buffer gets what the console
// would. The variables are flat uint (uintBitsToFloat-free: the bits as stored). A fragment shader never reads them.
// The decorations as in Ryujinx's SPIR-V back end (Declarations.cs XfbBuffer / XfbStride / Offset, MIT); the
// locations words per the hardware table (TransformFeedbackDescriptor).
#define XFB_RUNS 32
enum { XR_BUF, XR_OFF, XR_SRC, XR_N, XR_LOC, XR_K };  // run fields: buffer, byte offset, first output word, words, location
static int xfb_declare(Ctx *c, Str *s, const MaxwellXfb *x, int *run, ShaderInfo *info) {
    int n = 0;
    uint32_t used = c->out_attr_mask;
    for (int b = 0; b < 4; b++) {
        if (!x->count[b] || !x->stride[b]) continue;
        bool any = false;
        for (int j = 0; j < x->count[b] && j < 128;) {
            uint32_t w = x->loc[b][j];
            if (w < 0x1C || w >= 0xA0) { j++; continue; }  // (no output there: left as it was)
            int k = 1;
            while (k < 4 && j + k < x->count[b] && x->loc[b][j + k] == w + (uint32_t)k && ((w + (uint32_t)k) >> 2) == (w >> 2)) k++;
            int loc = -1;
            for (int l = 31; l >= 0 && loc < 0; l--) if (!(used & (1u << l))) loc = l;
            if (loc < 0 || n == XFB_RUNS) { fail(c, "transform feedback: more captured runs than free output locations"); return 0; }
            used |= 1u << loc;
            int *r = run + n * XR_K;
            r[XR_BUF] = b, r[XR_OFF] = j * 4, r[XR_SRC] = (int)w, r[XR_N] = k, r[XR_LOC] = loc;
            if (j * 4 + k * 4 > (int)x->stride[b]) { fail(c, "transform feedback: buffer %d word %d past its stride %u", b, j, x->stride[b]); return 0; }
            if (!any) sp(s, "layout(xfb_buffer = %d, xfb_stride = %u) out;\n", b, x->stride[b]);
            any = true;
            static const char *const ut[] = {"uint", "uvec2", "uvec3", "uvec4"};
            sp(s, "layout(location = %d, xfb_buffer = %d, xfb_offset = %d) flat out %s xfb%d;\n", loc, b, j * 4, ut[k - 1], n);
            n++;
            j += k;
        }
        if (any) info->xfb_mask |= (uint8_t)(1u << b);
    }
    return n;
}
static void xfb_store(Ctx *c, Str *s, const int *run, int n) {
    static const char sw[] = "xyzw";
    for (int i = 0; i < n; i++) {
        const int *r = run + i * XR_K;
        int w = r[XR_SRC], k = r[XR_N], comp = w & 3;
        char src[64];
        bool uint_src = false;
        if (w < 0x20) snprintf(src, sizeof src, "gl_Position");
        else {
            int a = (w - 0x20) >> 2;
            if (c->out_attr_mask & (1u << a)) { snprintf(src, sizeof src, "v%d", a); uint_src = (maxwell_vs_uint_outs >> a) & 1; }
            else snprintf(src, sizeof src, "vec4(0, 0, 0, 1)");  // (never written: the default)
        }
        char m[5] = {0};
        for (int q = 0; q < k; q++) m[q] = sw[comp + q];
        if (uint_src) sp(s, "  xfb%d = %s.%s;\n", i, src, m);
        else sp(s, "  xfb%d = floatBitsToUint(%s.%s);\n", i, src, m);
    }
}

// (ShaderKey.velocity, vertex) the body of the previous run: every read of a game constant buffer (cb3..cb17) reads
// last frame's copy pcb<k>, and a promoted word pcw[i] (push_promote) reads its word there. Identifiers only (cb<k>
// with no letter, digit or _ either side); the driver blocks cb0..cb2 stay this frame's.
// the game blocks a previous run reads: the shader's own (3..17) and those of its promoted words
static uint32_t vel_pmask(const ShaderInfo *info) {
    uint32_t m = info->cbuf_mask & 0x3FFF8u;
    for (int i = 0; i < info->npush; i++) if (info->push_cb[i] >= 3 && info->push_cb[i] < 18) m |= 1u << info->push_cb[i];
    return m;
}
static bool ident_ch(char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_'; }
static void vel_prev_body(const ShaderInfo *info, const char *b, Str *o) {
    const char *run = b, *p = b;
    while (*p) {
        bool start = p == b || !ident_ch(p[-1]);
        if (start && p[0] == 'c' && p[1] == 'b' && p[2] >= '0' && p[2] <= '9') {
            int k = 0, n = 2;
            while (p[n] >= '0' && p[n] <= '9' && k < 100) k = k * 10 + (p[n++] - '0');
            if (!ident_ch(p[n]) && k >= 3 && k < 18 && (vel_pmask(info) >> k & 1)) {
                sp(o, "%.*spcb%d", (int)(p - run), run, k);
                p += n; run = p;
                continue;
            }
        }
        if (start && !strncmp(p, "pcw[", 4)) {
            int i = 0, n = 0;
            if (sscanf(p + 4, "%d]%n", &i, &n) == 1 && n > 0 && i >= 0 && i < info->npush && info->push_cb[i] >= 3 && info->push_cb[i] < 18) {
                sp(o, "%.*spcb%d[%u][%u]", (int)(p - run), run, info->push_cb[i], (unsigned)(info->push_off[i] >> 4), (unsigned)((info->push_off[i] >> 2) & 3));
                p += 4 + n; run = p;
                continue;
            }
        }
        p++;
    }
    sp(o, "%s", run);
}

// The main body with its locals (registers, predicates, the flow state), into s. Twice for a velocity variant
// (ShaderKey.velocity): once in nh_prev_run() over last frame's constant buffers, once in main.
static void glsl_main_body(Ctx *c, Str *s, const char *body, bool any_branch, bool dbg) {
    for (int i = 0; i < 256; i++)
        if (c->reg_used[i]) sp(s, "  uint r%d = 0u;\n", i);
    for (int i = 0; i < 256; i++)  // (bindless_arms: which handle load ran)
        if (c->hsel_used[i]) sp(s, "  uint hsel%d = 0u;\n", i);
    for (int i = 0; i < 7; i++)
        if (c->pred_used[i]) sp(s, "  bool p%d = false;\n", i);
    if (c->uses_cc) sp(s, "  uint cc = 0u; bool ccz = false, ccs = false;\n");
    if (c->uses_ccv) sp(s, "  uint ccv = 0u;\n");
    if (c->uses_ccb) sp(s, "  bool ccb = false;\n");
    if (c->uses_local) sp(s, "  uint lmem[%d]; for (int li_ = 0; li_ < %d; li_++) lmem[li_] = 0u;\n", c->lmem_words, c->lmem_words);
    if (dbg) sp(s, maxwell_dbg_pc == 0xffffffffu ? "  float dbgv = 1.0f;\n" : "  float dbgv = -1.0f;\n");
    if (c->structured) {
        for (int g = 0; g < c->struct_vars; g++) sp(s, "  bool g%d = false;\n", g);
        if (c->uses_brx_t) for (int k = 0; k < c->brx_vars; k++) sp(s, "  uint brx_t%d = 0u;\n", k);
        sp(s, "%s", body);
    } else if (any_branch) {
        if (c->static_stacks) {
            sp(s, "  uint pc = 8u;\n");  // (the pops jump to resolved targets: no stacks)
        } else if (maxwell_glsl_stack_vars) {
            sp(s, "  uint pc = 8u; uint ssy_n = 0u, pbk_n = 0u, pcnt_n = 0u;\n");
            static const char *const stk[] = {"ssy", "pbk", "pcnt"};
            for (int j = 0; j < 3; j++) {
                sp(s, "  uint");
                for (int k = 0; k < 16; k++) sp(s, "%s %s%d = 0u", k ? "," : "", stk[j], k);
                sp(s, ";\n");
            }
        } else
            sp(s, "  uint pc = 8u; uint ssy[16]; uint ssy_n = 0u; uint pbk[16]; uint pbk_n = 0u; uint pcnt[16]; uint pcnt_n = 0u;\n");
        sp(s, "  bool exit_now = false;\n");
        sp(s, "  for (uint guard = 0u; guard < 100000u; guard++) {\n  switch (pc) {\n");
        sp(s, "%s", body);
        sp(s, "    exit_now = true; break;\n  default: exit_now = true; break;\n  }\n  if (exit_now) break;\n  }\n");
    } else {
        sp(s, "  do {\n%s  } while (false);\n", body);
    }
}

static ShaderInfo *glsl_finish(Ctx *c, bool any_branch, bool dbg) {
    ShaderInfo *info = c->info;
    const ShaderKey *key = c->key;
    int stage = c->stage;
    int xfb_run[XFB_RUNS][XR_K], xfb_runs = 0;  // (key->xfb: the capture variables, xfb_declare)
    Str body = {0};
    glsl_rewrite(c, &body, c->body.buf ? c->body.buf : "");
    push_promote(c, &body);
    sink_textures(c, &body);
    cb_rows(c, &body);
    vec_cbr(c, &body);
    if (info->uses_gmem && (info->cbuf_mask & (1u << GMEM_BUFFER_INDEX))) fail(c, "cbuf %d clashes with gmem", GMEM_BUFFER_INDEX);
    if (info->cbuf_mask >> 18) fail(c, "cbuf index out of range");
    for (int i = 0; i < info->ntex; i++)
        if (info->tex[i].shadow && info->tex[i].type == TEXTYPE_3D) fail(c, "3d shadow texture");
        else if (info->tex[i].type == TEXTYPE_2D_MS && c->tex_queried[i] && !c->fail) {
            // a TXQ's level count on a multisample slot (a sampler2DMS has no textureQueryLevels): its one level. The
            // slot's type may have been settled after the TXQ (by TLDS info 6), so the text is replaced here.
            char from[48];
            snprintf(from, sizeof from, "textureQueryLevels(t%d)", i);
            Str nb = {0};
            const char *p = body.buf ? body.buf : "", *q;
            while ((q = strstr(p, from))) { sp(&nb, "%.*s1", (int)(q - p), p); p = q + strlen(from); }
            sp(&nb, "%s", p);
            free(body.buf);
            body = nb;
        }
    if (c->fail) { free(body.buf); free(c->body.buf); free(c); return info; }
    // pool slots: their rscale row comes from the pool's meta buffer, by the captured handle
    for (int i = 0; i < info->ntex && !c->fail; i++) {
        if (!info->tex[i].pool) continue;
        char from[24], to[24];
        snprintf(from, sizeof from, "rscale[%d]", i + 1);
        snprintf(to, sizeof to, "prow(ph%d)", i);
        Str nb = {0};
        const char *p = body.buf ? body.buf : "", *q;
        while ((q = strstr(p, from))) { sp(&nb, "%.*s%s", (int)(q - p), p, to); p = q + strlen(from); }
        sp(&nb, "%s", p);
        free(body.buf);
        body = nb;
        info->pool_mask |= 1u << (info->tex[i].shadow ? POOL_DEP_BINDING + info->tex[i].type : POOL_TEX_BINDING + info->tex[i].type);
        info->pool_mask |= 1u << POOL_META_BINDING | 1u << (info->tex[i].shadow ? POOL_SMPC_BINDING : POOL_SMP_BINDING);
    }
    if (stage == STAGE_FRAGMENT && (c->handle_in_mask & c->in_attr_mask & c->ipa_nonflat_mask))
        fail(c, "bindless: pool handle from a mixed attribute (also read interpolated)");
    if (stage == STAGE_FRAGMENT) info->uint_in_mask = c->handle_in_mask & c->in_attr_mask;
    if (c->fail) { free(body.buf); free(c->body.buf); free(c); return info; }
    int set = stage == STAGE_FRAGMENT ? 1 : 0;
    Str s = {0};
    sp(&s, "#version 460\n");  // (the prelude's first line; an extension directive has to follow it)
    if (info->pool_mask) sp(&s, "#extension GL_EXT_nonuniform_qualifier : require\n");
    if (info->uses_gmem && maxwell_gmem_chunk_shift && maxwell_gmem_lazy) sp(&s, "#extension GL_EXT_buffer_reference : require\n");
    if (c->uses_ballot) sp(&s, "#extension GL_KHR_shader_subgroup_ballot : require\n");
    if (c->quad_swap_used) sp(&s, "#extension GL_KHR_shader_subgroup_quad : require\n");  // (quad_swap_fn)
    sp(&s, "%s", glsl_prelude + sizeof "#version 460\n" - 1);
    static int exact = -1;
    if (exact < 0) exact = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:exact_h2f") && atoi(gfxhost__getenv("NXGLUE_DEBUG_FEATURE:exact_h2f")) != 0;
    sp(&s, "%s%s", !exact && (stage == STAGE_FRAGMENT || stage == STAGE_COMPUTE) ? glsl_h2f_native : glsl_h2f_exact,
       glsl_prelude_half);
    // (maxwell_glsl_fast_minmax) the GPU's own min / max / saturation for the code after here: Adreno, as D3D requires,
    // returns the operand that isn't NaN from min / max and saturates NaN to 0 - the Maxwell semantics the helpers above
    // spell out with NaN tests (two tests and selects each, ~40 in the lit pass's light loop: 1717 -> 1637
    // instructions). From LASRecompAndroid by mamcjr (MIT).
    if (maxwell_glsl_fast_minmax) sp(&s, "#define fmin min\n#define fmax max\n#define saturate(x) clamp((x), 0.0f, 1.0f)\n");
    // (maxwell_glsl_quad_deriv) the horizontal / vertical / diagonal quad neighbour's value: the value plus or minus
    // its fine derivative, by the pixel's side of the quad
    if (c->nan_zero_used) sp(&s, "float nvnz(float v) { return isnan(v) ? 0.0f : v; }\n");  // (glsl_nan_zero)
    // (rt_kind 3) a colour value for a 16-bit float target: finite values past the format's +-65504 saturate to it, as
    // Maxwell and RADV store them; Mali (and likely Adreno) would store +-Inf. Inf and NaN pass unchanged.
    if (stage == STAGE_FRAGMENT && key) {
        bool f16 = false;
        bool rtz = false;
        for (int rt = 0; rt < 8; rt++) f16 |= key->rt_kind[rt] == 3, rtz |= key->rt_kind[rt] == 4;
        if (f16) sp(&s, "float f16sat(float v) { return (abs(v) > 65504.0f && !isinf(v)) ? sign(v) * 65504.0f : v; }\n");
        // (rt_kind 4, NXGLUE_DEBUG_TEST=f16_rtz) the same target with the value rounded toward zero to the nearest fp16 value
        // first, as Maxwell's colour export converts it (the D3D rule); the driver's own conversion of the result is
        // then exact whatever its rounding. A GPU that rounds to nearest even made one game's RG16F linear depth,
        // compared against an R32F depth with a 1e-5 tolerance, read as farther in about half the pixels (dark patches
        // and a halo; the behaviour reported in seedds/nxnative PR #3348, implemented here independently). Integer
        // forms only (a NaN's low mantissa bits masked off would read as Inf): Inf and NaN pass, finite values past
        // 65504 give 65504, the fp16 normal range keeps the top 10 mantissa bits, below 2^-14 the fp16 subnormal step
        // 2^-24 truncates (shader.h MAXWELL_F16RTZ_FN; tests/core/t_core_f16rtz.c checks it against a C reference).
        if (rtz) sp(&s, "%s", maxwell_f16rtz_glsl);
    }
    if (c->shfl_used) sp(&s, "%s\n", maxwell_shfl_fn);  // (shfl_segment)
    if (c->quad_deriv_used)
        sp(&s, "float nvq_xor1(float v) { float d = dFdxFine(v); return (int(gl_FragCoord.x) & 1) == 0 ? v + d : v - d; }\n"
               "float nvq_xor2(float v) { float d = dFdyFine(v); return (int(gl_FragCoord.y) & 1) == 0 ? v + d : v - d; }\n"
               "float nvq_xor3(float v) { return nvq_xor2(nvq_xor1(v)); }\n");
    for (int i = 0; i < 18; i++) {
        if (!(info->cbuf_mask & (1u << i))) continue;
        uint32_t n = info->cbuf_size[i] / 16;
        if (c->cbuf_need[i] > n) n = c->cbuf_need[i];
        if ((info->cbuf_dynamic & (1u << i)) && n < 4096) n = 4096;
        if (!n) n = 1;
        sp(&s, "layout(std140, set = %d, binding = %d) uniform CB%d { uvec4 cb%d[%u]; };\n", set, i, i, i, n);
    }
    if (info->npush) sp(&s, "layout(push_constant) uniform PC { layout(offset = %u) uint pcw[%d]; };\n", info->push_base, info->npush);  // (push_promote)
    // (key->velocity) the velocity variant: which kind (ShaderInfo.vel), last frame's blocks, the jitter block
    bool vel_vs = stage == STAGE_VERTEX && key && key->velocity && !dbg, vel_fs = stage == STAGE_FRAGMENT && key && key->velocity && !dbg;
    if (vel_vs) {
        bool clash = (c->out_attr_mask >> VEL_LOC & 3u) || key->xfb;  // (the game's varyings or the capture outputs there)
        info->vel = clash || c->uses_gmem_store || info->nimg || c->gatom_ops ? 2 : 1;  // (side effects would run twice)
        if (!clash) {
            sp(&s, "layout(location = %d) out vec4 nh_c;\nlayout(location = %d) out vec4 nh_p;\n", VEL_LOC, VEL_LOC + 1);
            sp(&s, "layout(std140, set = %d, binding = %d) uniform NhT { vec4 nh_jit; };\n", set, NHT_BINDING);
        }
        if (info->vel == 1) {
            uint32_t pm = vel_pmask(info);
            for (int i = 3; i < 18; i++) {
                if (!(pm >> i & 1)) continue;
                uint32_t n = info->cbuf_size[i] / 16;
                if (c->cbuf_need[i] > n) n = c->cbuf_need[i];
                if ((info->cbuf_dynamic & (1u << i)) && n < 4096) n = 4096;
                if (!n) n = 1;
                sp(&s, "layout(std140, set = %d, binding = %d) uniform PCB%d { uvec4 pcb%d[%u]; };\n", set, PCB_BINDING + i, i, i, n);
            }
        }
    } else if (vel_fs) {
        info->vel = (c->in_attr_mask >> VEL_LOC & 3u) || key->velocity > 8 ||
                    (((c->omap_target | c->omap_bcast) >> ((key->velocity - 1) * 4)) & 0xFu) ? 2 : 1;  // (a varying or output clash)
        if (info->vel == 1)
            sp(&s, "layout(location = %d) in vec4 nh_c;\nlayout(location = %d) in vec4 nh_p;\nlayout(location = %d) out vec4 nh_mv;\n",
               VEL_LOC, VEL_LOC + 1, key->velocity - 1);
    }
    // (key->rt_cap, exec_rt.c) the ray-tracing capture variant: the positions' buffer and the draw's slot block
    bool rtc_vs = stage == STAGE_VERTEX && key && key->rt_cap && !dbg;
    if (rtc_vs)
        sp(&s, "layout(std430, set = %d, binding = %d) writeonly buffer NhRtCap { vec4 nh_rc[]; };\n"
               "layout(std140, set = %d, binding = %d) uniform NhRtD { ivec4 nh_rd; };\n", set, RTC_BINDING, set, RTD_BINDING);
    for (int k = 0; k < 16; k++)  // (maxwell_gmem_ssbo: gss_load) the storage slots read as their own buffers
        if (c->gss_used & (1u << k))
            sp(&s, "layout(std430, set = %d, binding = %d) readonly buffer GS%d { uint w[]; } gs%d_;\n", set, GSS_BINDING + k, k, k);
    info->gss_mask = c->gss_used;
    if (info->uses_gmem && !maxwell_gmem_chunk_shift) {
        sp(&s, "layout(std430, set = %d, binding = %d) %sbuffer GMem { uint w[]; } gmem_;\n", set, GMEM_BUFFER_INDEX,
           c->uses_gmem_store ? "" : "readonly ");
        sp(&s, "#define GMR(i) gmem_.w[i]\n");
        if (c->uses_gmem_store)
            sp(&s, "#define GMW(i, v) gmem_.w[i] = (v)\n#define GMAND(i, m) atomicAnd(gmem_.w[i], m)\n"
                   "#define GMOR(i, m) atomicOr(gmem_.w[i], m)\n");
        if (c->gatom_ops) gatom_prelude(c, &s, 0, 1, 0, false);
    } else if (info->uses_gmem && !maxwell_gmem_lazy) {  // the heap in windows, one binding each, plain branches (shader.h)
        int n = maxwell_gmem_chunks(), ws = (int)maxwell_gmem_chunk_shift - 2, cs = GMEM_CHUNK_SET(stage);
        for (int k = 0; k < n; k++)
            sp(&s, "layout(std430, set = %d, binding = %d) %sbuffer GMem%d { uint w[]; } gmem%d_;\n", cs, GMEM_CHUNK_BINDING + k,
               c->uses_gmem_store ? "" : "readonly ", k, k);
        sp(&s, "uint GMR_(uint i) { uint c = i >> %du, o = i & 0x%xu;\n", ws, (1u << ws) - 1);
        for (int k = 0; k < n; k++) sp(&s, "  if (c == %du) return gmem%d_.w[o];\n", k, k);
        sp(&s, "  return 0u; }\n#define GMR(i) GMR_(i)\n");
        if (c->uses_gmem_store) {
            static const char *const ops[3][2] = {{"GMW_", "gmem%d_.w[o] = v"}, {"GMAND_", "atomicAnd(gmem%d_.w[o], v)"},
                                                  {"GMOR_", "atomicOr(gmem%d_.w[o], v)"}};
            for (int op = 0; op < 3; op++) {
                sp(&s, "void %s(uint i, uint v) { uint c = i >> %du, o = i & 0x%xu;\n", ops[op][0], ws, (1u << ws) - 1);
                for (int k = 0; k < n; k++) {
                    char body[64];
                    snprintf(body, sizeof body, ops[op][1], k);
                    sp(&s, "  if (c == %du) { %s; return; }\n", k, body);
                }
                sp(&s, "}\n");
            }
            sp(&s, "#define GMW(i, v) GMW_(i, v)\n#define GMAND(i, m) GMAND_(i, m)\n#define GMOR(i, m) GMOR_(i, m)\n");
        }
        if (c->gatom_ops) gatom_prelude(c, &s, 1, n, ws, false);
    } else if (info->uses_gmem) {  // chunks imported lazily: a table of device addresses, buffer references (shader.h)
        int ws = (int)maxwell_gmem_chunk_shift - 2, cs = GMEM_CHUNK_SET(stage);
        bool direct = stage != STAGE_COMPUTE;  // (compute: its storage buffers are in gfast_ already)
        sp(&s, "layout(std140, set = %d, binding = %d) uniform GChunks { uvec4 gchunk[%d]; };\n", cs, GMEM_CHUNK_BINDING, GMEM_CHUNKS_MAX);
        sp(&s, "layout(buffer_reference, std430, buffer_reference_align = 4) %sbuffer GW { uint w[]; };\n", c->uses_gmem_store ? "" : "readonly ");
        // Misses are counted with atomics on GMiss: a side effect, which in a fragment shader turns early depth / stencil
        // tests off - every overdrawn fragment ran in full (UHD 770 main pass 13.3 ms vs 8.4). So a fragment shader
        // whose own result can't depend on late tests (no discard or depth output, no stores) declares
        // early tests (glsl_early_tests) and keeps its counter; one that can't (discard / depth, no stores)
        // counts nothing - it would cost those tests - and relies on the runtime bringing its chunks in before the draw:
        // the bound storage buffers' chunks (gmem_chunk_bind), pointers in uniform buffers, the chunks other shaders
        // missed (cache/gmem_chunks.txt). NXGLUE_DEBUG_FEATURE=gmem_fs_miss=1 (maxwell_gmem_fs_miss): every shader counts, no
        // early tests (as before; to find a chunk only such a shader reaches).
        bool count = stage != STAGE_FRAGMENT || maxwell_gmem_fs_miss || c->uses_gmem_store || glsl_early_tests(c);
        if (count) {
            sp(&s, "layout(std430, set = %d, binding = %d) buffer GMiss { uint n[%d]; uint w[%d]; } gmiss_;\n", cs, GMEM_MISS_BINDING,
               GMEM_CHUNKS_MAX, GMEM_CHUNKS_MAX);
            sp(&s, "void gmiss(uint c, uint i) { atomicAdd(gmiss_.n[c], 1u); atomicMin(gmiss_.w[c], i); }\n");
        } else {
            sp(&s, "void gmiss(uint c, uint i) { }\n");
        }
        // (gchunk[c]: x, y = device address, z = words; the first word's chunk holds the whole aligned access)
        sp(&s, "#define GMC(i) ((i) >> %du)\n#define GMO(i) ((i) & 0x%xu)\n", ws, (1u << ws) - 1);
        if (direct) {  // (gd[k]: x = the chunk's first word, y = its words (0: unused), z, w = its device address; GDir<k>: it)
            sp(&s, "layout(push_constant) uniform GDirect { uvec4 gd[%d]; };\n", GMEM_DIRECT_MAX);
            for (int k = 0; k < GMEM_DIRECT_MAX; k++)
                sp(&s, "layout(std430, set = %d, binding = %d) %sbuffer GDir%d { uint w[]; } gdir%d_;\n", cs, GMEM_DIRECT_BINDING + k,
                   c->uses_gmem_store ? "" : "readonly ", k, k);
        }
        // Each access: the draw's storage buffer chunks first (gd, uniform: no table read, no miss path), then the table.
        static const struct { const char *head, *act, *miss; int last; bool store; } fn[] = {
            {"uint GMR1(uint i)", "return p.w[o];", "return 0u;", 0, false},
            {"uvec2 GMR2(uint i)", "return uvec2(p.w[o], p.w[o + 1u]);", "return uvec2(0u);", 1, false},
            {"uvec4 GMR4(uint i)", "return uvec4(p.w[o], p.w[o + 1u], p.w[o + 2u], p.w[o + 3u]);", "return uvec4(0u);", 3, false},
            {"void GMW1(uint i, uint v)", "p.w[o] = v; return;", "", 0, true},
            {"void GMW2(uint i, uvec2 v)", "p.w[o] = v.x; p.w[o + 1u] = v.y; return;", "", 1, true},
            {"void GMW4(uint i, uvec4 v)", "p.w[o] = v.x; p.w[o + 1u] = v.y; p.w[o + 2u] = v.z; p.w[o + 3u] = v.w; return;", "", 3, true},
            {"void GMAND1(uint i, uint v)", "atomicAnd(p.w[o], v); return;", "", 0, true},
            {"void GMOR1(uint i, uint v)", "atomicOr(p.w[o], v); return;", "", 0, true},
        };
        for (int f = 0; f < (int)(sizeof fn / sizeof fn[0]); f++) {
            if (fn[f].store && !c->uses_gmem_store) continue;
            sp(&s, "%s { uint o;", fn[f].head);
            if (direct)  // (whole chunks: an aligned access in one never leaves it; the storage buffer, not the address)
                for (int k = 0; k < GMEM_DIRECT_MAX; k++) {
                    char act[192], *d = act;
                    for (const char *a = fn[f].act; *a && d < act + sizeof act - 8; a++) {
                        if (a[0] == 'p' && a[1] == '.') d += snprintf(d, 8, "gdir%d_", k);
                        else *d++ = *a;
                    }
                    *d = 0;
                    sp(&s, " o = i - gd[%d].x; if (o < gd[%d].y) { %s }", k, k, act);
                }
            char lim[16];
            if (fn[f].last) snprintf(lim, sizeof lim, "o + %du", fn[f].last); else snprintf(lim, sizeof lim, "o");
            sp(&s, " uint c = GMC(i); o = GMO(i); uvec4 e = gchunk[c]; if (%s < e.z) { GW p = GW((uint64_t(e.y) << 32) | uint64_t(e.x)); %s } "
                       "gmiss(c, i); %s }\n", lim, fn[f].act, fn[f].miss);
        }
        sp(&s, "#define GMR(i) GMR1(i)\n");
        if (c->uses_gmem_store) sp(&s, "#define GMW(i, v) GMW1(i, v)\n#define GMAND(i, m) GMAND1(i, m)\n#define GMOR(i, m) GMOR1(i, m)\n");
        if (c->gatom_ops) gatom_prelude(c, &s, 2, 0, ws, direct);
    }
    if (info->uses_gmem_map) {  // (compute) the dispatch's storage buffers, device-local: gmap[i] = heap offset, size, word
        sp(&s, "layout(std140, set = %d, binding = %d) uniform GMap { uvec4 gmap[%d]; };\n", set, GMAP_BUFFER_INDEX, GMAP_MAX + 1);
        sp(&s, "layout(std430, set = %d, binding = %d) %sbuffer GFast { uint w[]; } gfast_;\n", set, GFAST_BUFFER_INDEX,
           c->uses_gmem_store ? "" : "readonly ");
        if (maxwell_gmem_mirror)  // (copies: g and the entries' starts are 64-bit offsets from the heap base, .w the
                                  //  start's high word (exec_mirror.c gmir_table): ranges below or far above the heap
                                  //  match too; 32-bit compares - o's high word is 0 when gh - .w equals o's borrow)
            sp(&s, "uint gfind(uint64_t g) { uint gl = uint(g), gh = uint(g >> 32ul); uint n = gmap[%d].x; "
                   "for (uint i = 0u; i < n; i++) { uint o = gl - gmap[i].x; "
                   "if (o < gmap[i].y && gh - gmap[i].w == uint(gl < gmap[i].x)) return gmap[i].z + (o >> 2); } return 0xFFFFFFFFu; }\n",
               GMAP_MAX);
        else
        sp(&s, "uint gfind(uint g) { uint n = gmap[%d].x; for (uint i = 0u; i < n; i++) { uint o = g - gmap[i].x; "
               "if (g >= gmap[i].x && o < gmap[i].y) return gmap[i].z + (o >> 2); } return 0xFFFFFFFFu; }\n", GMAP_MAX);
        if (c->uses_gmem_store && !maxwell_gmem_mirror)  // (the stores' lookup: a store inside entry i's bound bytes - gmap[i].w, exec.c gmap_build -
                                 //  writes the dispatch's stamp to GFast word GFAST_FLAG_WORD + i; the padding doesn't count)
            sp(&s, "uint gfindw(uint g) { uint n = gmap[%d].x; for (uint i = 0u; i < n; i++) { uint o = g - gmap[i].x; "
                   "if (g >= gmap[i].x && o < gmap[i].y) { if (o >= (gmap[i].w & 0xFFu) && (o >> 2) < (gmap[i].w >> 8)) "
                   "gfast_.w[%uu + i] = gmap[%d].y; return gmap[i].z + (o >> 2); } } "
                   "return 0xFFFFFFFFu; }\n", GMAP_MAX, GFAST_FLAG_WORD, GMAP_MAX);
    }
    // (storage images, emit_sust) direct stores into a scaled image: every store per pixel, no shared memory or barrier
    // (sust_per_pixel), a row free above the textures'
    bool tiles = c->uses_shared || (c->body.len && strstr(c->body.buf, "barrier()"));
    for (int i = 0; i < c->sc_npend; i++) {  // the whole-body test (sc_glob) for the stores the block test didn't prove
        int k = c->sc_pend[i].kna >> 10, n = c->sc_pend[i].kna >> 8 & 3, a = c->sc_pend[i].kna & 0xff;
        size_t at = c->sc_pend[i].at;
        if (c->img_side >> k & 1) continue;
        const char *b = c->body.len ? c->body.buf : "";
        int x = gfxhost__mx_sust_reg_class_at(b, at, a), y = gfxhost__mx_sust_reg_class_at(b, at, a + 1);
        int z = n == 3 ? gfxhost__mx_sust_reg_class_at(b, at, a + 2) : 0;
        if (!sc_pixel(x, y, z)) c->img_side |= (uint8_t)(1u << k);
    }
    for (int i = 0; i < info->nimg; i++) {
        if (info->img[i].scaled && (tiles || (c->img_side >> i & 1) || info->ntex + 1 > IMG_RSCALE_ROW(IMG_MAX - 1))) info->img[i].scaled = 0;
        if (info->img[i].scaled) c->uses_rscale = true;
    }
    if (c->uses_rscale && stage != STAGE_VERTEX) {
        sp(&s, "layout(std140, set = %d, binding = 18) uniform RScale { vec4 rscale[%d]; };\n", set,
           key && key->flip_x ? 66 : 65);  // ([65]: mirror mode's render target width)
        info->uses_rscale = true;
    }
    bool atest = !dbg && glsl_alpha_test(c);
    if (atest) {
        sp(&s, "layout(std140, set = %d, binding = %d) uniform ARef { vec4 aref; };\n", set, AREF_BINDING);
        info->uses_aref = true;
    }
    // (key->point_size) a point list draw: the size the command buffer set, unless the shader writes its own
    if (stage == STAGE_VERTEX && key && key->point_size && !info->writes_point_size) {
        sp(&s, "layout(std140, set = %d, binding = %d) uniform PSize { vec4 psize; };\n", set, PSIZE_BINDING);
        info->uses_psize = true;
    }
    for (int i = 0; i < info->nimg; i++) {  // (storage images: emit_sust)
        static const char *const it[] = {[TEXTYPE_1D] = "image1D", [TEXTYPE_1D_ARRAY] = "image1DArray", [TEXTYPE_2D] = "image2D",
                                         [TEXTYPE_2D_ARRAY] = "image2DArray", [TEXTYPE_3D] = "image3D"};
        sp(&s, "layout(set = %d, binding = %d) uniform writeonly %s img%d;\n", set, IMG_BINDING + i, it[info->img[i].type], i);
        if (info->img[i].scaled) sp(&s, "#define IMGROW%d rscale[%d]\n", i, IMG_RSCALE_ROW(i));
        else if (c->body.len && strstr(c->body.buf, "IMGROW")) sp(&s, "#define IMGROW%d vec4(1.0f, 1.0f, 0.0f, 0.0f)\n", i);
    }
    if (info->pool_mask) {  // (shader.h maxwell_pool_textures)
        static const char *const tn[] = {[TEXTYPE_1D] = "texture1D", [TEXTYPE_2D] = "texture2D", [TEXTYPE_3D] = "texture3D",
                                         [TEXTYPE_CUBE] = "textureCube", [TEXTYPE_2D_ARRAY] = "texture2DArray",
                                         [TEXTYPE_CUBE_ARRAY] = "textureCubeArray", [TEXTYPE_1D_ARRAY] = "texture1DArray",
                                         [TEXTYPE_BUFFER] = "texture2D", [TEXTYPE_2D_MS] = "texture2DMS"};
        int ps = POOL_SET(stage);
        sp(&s, "layout(std430, set = %d, binding = %d) readonly buffer PMeta { uvec4 n; vec4 m[]; } pmeta_;\n", ps, POOL_META_BINDING);
        sp(&s, "uint ptic(uint h) { return min(h & 0xFFFFFu, pmeta_.n.x); }\nuint ptsc(uint h) { return min(h >> 20, pmeta_.n.y); }\n"
               "vec4 prow(uint h) { return pmeta_.m[ptic(h)]; }\n");
        if (info->pool_mask & (1u << POOL_SMP_BINDING)) sp(&s, "layout(set = %d, binding = %d) uniform sampler psmp[];\n", ps, POOL_SMP_BINDING);
        if (info->pool_mask & (1u << POOL_SMPC_BINDING)) sp(&s, "layout(set = %d, binding = %d) uniform samplerShadow psmpc[];\n", ps, POOL_SMPC_BINDING);
        for (int ty = 0; ty <= TEXTYPE_2D_MS; ty++) {
            if (info->pool_mask & (1u << (POOL_TEX_BINDING + ty))) sp(&s, "layout(set = %d, binding = %d) uniform %s ptex%d[];\n", ps, POOL_TEX_BINDING + ty, tn[ty], ty);
            if (info->pool_mask & (1u << (POOL_DEP_BINDING + ty))) sp(&s, "layout(set = %d, binding = %d) uniform %s pdep%d[];\n", ps, POOL_DEP_BINDING + ty, tn[ty], ty);
        }
    }
    for (int i = 0; i < info->ntex; i++) {
        ShaderTexture *t = &info->tex[i];
        t->stencil = glsl_stencil_slot(c, i);  // (the runtime binds the stencil view and a nearest sampler there)
        if (t->pool) {  // the pool arrays at the handle captured in ph<i> (pool_slot)
            sp(&s, "uint ph%d = 0u;\n#define t%d %s(%s%d[nonuniformEXT(ptic(ph%d))], %s[nonuniformEXT(ptsc(ph%d))])\n", i, i, glsl_sampler_type(t),
               t->shadow ? "pdep" : "ptex", t->type, i, t->shadow ? "psmpc" : "psmp", i);
        } else
        sp(&s, "layout(set = %d, binding = %d) uniform %s t%d;\n", set, 32 + i, glsl_sampler_type(t), i);
        // size of level l as (width, height, depth or layers)
        switch (t->type) {
        case TEXTYPE_1D: sp(&s, "ivec3 tsize%d(int l) { return ivec3(textureSize(t%d, l), 1, 1); }\n", i, i); break;
        case TEXTYPE_1D_ARRAY: sp(&s, "ivec3 tsize%d(int l) { ivec2 s = textureSize(t%d, l); return ivec3(s.x, 1, s.y); }\n", i, i); break;
        case TEXTYPE_3D: case TEXTYPE_2D_ARRAY: case TEXTYPE_CUBE_ARRAY:
            sp(&s, "ivec3 tsize%d(int l) { return textureSize(t%d, l); }\n", i, i); break;
        case TEXTYPE_2D_MS: sp(&s, "ivec3 tsize%d(int l) { return ivec3(textureSize(t%d), 1); }\n", i, i); break;  // (one level)
        default: sp(&s, "ivec3 tsize%d(int l) { return ivec3(textureSize(t%d, l), 1); }\n", i, i);
        }
    }
    if (stage == STAGE_VERTEX) {
        for (int i = 0; i < 32; i++) {
            if (!(c->in_attr_mask & (1u << i))) continue;
            int kind = key ? key->attr_kind[i] : 0;
            sp(&s, "layout(location = %d) in %s a%d;\n", i, kind == 1 ? "ivec4" : kind == 2 ? "uvec4" : "vec4", i);
        }
        // depth pre-pass + EQUAL test needs identical positions from different shaders: invariant, and precise so no
        // compiler fuses or reorders the math feeding it (MSL gets this from preserveInvariance; without it foliage
        // drawn twice flickered black)
        sp(&s, "invariant gl_Position;\nprecise gl_Position;\n");
        for (int i = 0; i < 32; i++)
            if (c->out_attr_mask & (1u << i))
                sp(&s, (maxwell_vs_uint_outs >> i) & 1 ? "layout(location = %d) flat out uvec4 v%d;\n" : "layout(location = %d) out vec4 v%d;\n", i, i);
        if (key && key->xfb && maxwell_xfb) xfb_runs = xfb_declare(c, &s, maxwell_xfb, &xfb_run[0][0], info);
    } else if (stage == STAGE_FRAGMENT) {
        for (int i = 0; i < 32; i++) {
            if (!(c->in_attr_mask & (1u << i))) continue;
            const char *interp = (c->flat_mask & (1u << i)) ? "flat " : (c->noperspective_mask & (1u << i)) ? "noperspective " : "";
            if (info->uint_in_mask & (1u << i)) sp(&s, "layout(location = %d) flat in uvec4 v%d;\n", i, i);  // (a pool handle's bits)
            else sp(&s, "layout(location = %d) %sin vec4 v%d;\n", i, interp, i);
        }
        for (int rt = 0; rt < 8; rt++) {
            if (!(((c->omap_target | c->omap_bcast) >> (rt * 4)) & 0xF)) continue;
            int kind = key ? key->rt_kind[rt] : 0;
            sp(&s, "layout(location = %d) out %s c%d;\n", rt, kind == 1 ? "ivec4" : kind == 2 ? "uvec4" : "vec4", rt);
        }
        if (c->omap_depth && !c->depth_fragz) info->writes_depth = true;
        if (glsl_early_tests(c)) sp(&s, "layout(early_fragment_tests) in;\n");
    } else {
        sp(&s, "layout(local_size_x_id = 0, local_size_y_id = 1, local_size_z_id = 2) in;\n");
        if (c->uses_shared) sp(&s, "shared uint smem[%d];\n", c->smem_words);
    }
    if (vel_vs && info->vel == 1) {  // the previous run: its outputs are written over by main's, its position kept
        Str pb = {0};
        vel_prev_body(info, body.buf ? body.buf : "", &pb);
        sp(&s, "void nh_prev_run() {\n  gl_Position = vec4(0, 0, 0, 1);\n");
        glsl_main_body(c, &s, pb.buf ? pb.buf : "", any_branch, dbg);
        sp(&s, "}\n");
        free(pb.buf);
    }
    sp(&s, "void main() {\n");
    if (vel_vs && info->vel == 1) sp(&s, "  nh_prev_run();\n  vec4 nh_pp = gl_Position;\n");
    if (stage == STAGE_VERTEX) {
        sp(&s, "  gl_Position = vec4(0, 0, 0, 1);\n");
        for (int i = 0; i < 32; i++)
            if (c->out_attr_mask & (1u << i)) sp(&s, (maxwell_vs_uint_outs >> i) & 1 ? "  v%d = uvec4(0u, 0u, 0u, 0x3f800000u);\n" : "  v%d = vec4(0, 0, 0, 1);\n", i);
        if (info->writes_point_size) sp(&s, "  gl_PointSize = 0.0f;\n");
        else if (info->uses_psize) sp(&s, "  gl_PointSize = psize.x;\n");
    }
    glsl_main_body(c, &s, body.buf ? body.buf : "", any_branch, dbg);
    free(body.buf);
    if (stage == STAGE_VERTEX) {
        if (xfb_runs > 0) xfb_store(c, &s, &xfb_run[0][0], xfb_runs);
        if (key && key->flip_y) sp(&s, "  gl_Position.y = -gl_Position.y;\n");
        if (key && key->flip_x) sp(&s, "  gl_Position.x = -gl_Position.x;\n");
        if (vel_vs && !((c->out_attr_mask >> VEL_LOC & 3u) || key->xfb)) {
            // the clip positions in the target's orientation (after the flips), without jitter; then the jitter
            if (info->vel == 1) {
                if (key->flip_y) sp(&s, "  nh_pp.y = -nh_pp.y;\n");
                if (key->flip_x) sp(&s, "  nh_pp.x = -nh_pp.x;\n");
                sp(&s, "  nh_c = vec4(gl_Position.xyw, nh_jit.z);\n  nh_p = vec4(nh_pp.xyw, nh_jit.w);\n");
            } else
                sp(&s, "  nh_c = vec4(gl_Position.xyw, %.2ff);\n  nh_p = vec4(gl_Position.xyw, 0.0f);\n", VEL_MASK_ZERO);
            sp(&s, "  gl_Position.xy += nh_jit.xy * gl_Position.w;\n");
        }
        if (key && key->depth_minus_one) sp(&s, "  gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5f;\n");
        if (rtc_vs)   // (exec_rt.c) the position as drawn: (x, y, w) in the camera's clip-linear space, z for the depth check
            sp(&s, "  { vec4 q_ = gl_Position.xywz;\n    if (any(isnan(q_)) || any(isinf(q_))) q_ = vec4(0.0f);\n"
                   "    int i_ = nh_rd.x + gl_VertexIndex + (gl_InstanceIndex - nh_rd.z) * nh_rd.y;\n"
                   "    nh_rc[clamp(i_, 0, nh_rd.w)] = q_; }\n");
    } else if (stage == STAGE_FRAGMENT) {
        int r = 0;
        for (int rt = 0; rt < 8; rt++) {
            uint32_t m = (c->omap_target >> (rt * 4)) & 0xF;
            if (!m) continue;
            int kind = key ? key->rt_kind[rt] : 0;
            const char *cv = kind == 1 ? "int" : kind == 2 ? "uint" : "";
            for (int comp = 0; comp < 4; comp++) {
                if (!(m & (1u << comp))) continue;
                if (dbg) {
                    if (comp == 3) sp(&s, "  c%d[%d] = %s(1.0f);\n", rt, comp, cv);
                    else sp(&s, "  c%d[%d] = %s(dbgv);\n", rt, comp, cv);
                } else if (r < 256 && c->reg_used[r]) {
                    if (kind == 3) sp(&s, "  c%d[%d] = f16sat(as_f(r%d));\n", rt, comp, r);
                    else if (kind == 0 || kind == 4) sp(&s, "  c%d[%d] = as_f(r%d);\n", rt, comp, r);
                    else sp(&s, "  c%d[%d] = %s(r%d);\n", rt, comp, cv, r);
                } else {
                    sp(&s, "  c%d[%d] = 0;\n", rt, comp);
                }
                r++;
            }
        }
        for (int rt = 1; rt < 8 && c->omap_bcast; rt++) {  // (MRT off: target 0's registers, r0.. in its mask order)
            uint32_t m = (c->omap_bcast >> (rt * 4)) & 0xF;
            int kind = key ? key->rt_kind[rt] : 0;
            const char *cv = kind == 1 ? "int" : kind == 2 ? "uint" : "";
            for (int comp = 0, q = 0; comp < 4; comp++) {
                if (!(m & (1u << comp))) continue;
                if (dbg) sp(&s, comp == 3 ? "  c%d[%d] = %s(1.0f);\n" : "  c%d[%d] = %s(dbgv);\n", rt, comp, cv);
                else if (c->reg_used[q]) {
                    if (kind == 3) sp(&s, "  c%d[%d] = f16sat(as_f(r%d));\n", rt, comp, q);
                    else if (kind == 0 || kind == 4) sp(&s, "  c%d[%d] = as_f(r%d);\n", rt, comp, q);
                    else sp(&s, "  c%d[%d] = %s(r%d);\n", rt, comp, cv, q);
                } else sp(&s, "  c%d[%d] = 0;\n", rt, comp);
                q++;
            }
        }
        if (atest) {  // (glsl_alpha_test: the game's own alpha)
            static const char *const op[8] = {"", "false", "c0.a < aref.x", "c0.a == aref.x", "c0.a <= aref.x",
                                              "c0.a > aref.x", "c0.a != aref.x", "c0.a >= aref.x"};
            sp(&s, "  if (!(%s)) discard;\n", op[key->alpha_func]);
        }
        if (vel_fs && info->vel == 1) {
            // the motion vector (UV delta to last frame's position, y down: the target's orientation), the reactive
            // value (colour 0's alpha: written only by blended draws, the pipeline's channel mask) and the mask
            bool a0 = (c->omap_target & 8u) && (!key || key->rt_kind[0] == 0);
            sp(&s, "  nh_mv = vec4((nh_p.xy / nh_p.z - nh_c.xy / nh_c.z) * vec2(0.5f, 0.5f * nh_p.w), %s, nh_c.w);\n", a0 ? "clamp(c0.a, 0.0f, 1.0f)" : "1.0f");
        }
        // (rt_kind 4) round toward zero last, so the value stored is the one rounded
        for (int rt = 0; rt < 8 && key; rt++) {
            uint32_t m = ((c->omap_target | c->omap_bcast) >> (rt * 4)) & 0xF;
            if (key->rt_kind[rt] != 4 || !m) continue;
            for (int comp = 0; comp < 4; comp++)
                if (m & (1u << comp)) sp(&s, "  c%d[%d] = f16rtz(c%d[%d]);\n", rt, comp, rt, comp);
        }
        if (c->omap_depth && c->depth_fragz) {
            // (fs_depth_fragz) the output is gl_FragCoord.z: left out, the fixed-function depth is the same value, and
            // the driver keeps early depth / stencil tests and HiZ (Intel), early-Z / hidden surface removal (tilers)
            unsigned n = ++maxwell_depth_fragz_dropped;
            if (n <= 2 || (n & (n - 1)) == 0) fprintf(stderr, "[shader] fragment depth output = gl_FragCoord.z, left out: %u shaders\n", n);
        } else if (c->omap_depth) {
            if (c->reg_used[r + 1]) sp(&s, "  gl_FragDepth = as_f(r%d);\n", r + 1);
            else sp(&s, "  gl_FragDepth = gl_FragCoord.z;\n");
        }
    }
    sp(&s, "}\n");
    info->msl = s.buf;
    info->attr_mask = c->in_attr_mask;
    info->out_mask = stage == STAGE_FRAGMENT ? c->omap_target | c->omap_bcast : c->out_attr_mask;
    info->mrt_bcast = c->omap_bcast != 0;
    for (int i = 0; i < 18; i++) info->cbuf_used[i] = (info->cbuf_dynamic & (1u << i)) ? 0 : c->cbuf_need[i] * 16;
    free(c->body.buf);
    free(c);
    return info;
}

// BRX (indirect branch, Vulkan / GLSL only): label just the targets its jump table can name. A BRX used to make every
// instruction a case of the dispatcher switch (any one may be a target): hundreds of cases falling into each other
// inside the dispatcher loop. Suspected of what AMD's Windows driver never finishes building (issue #237: the dialogue
// body text's vertex shader stayed "building", its draws skipped - Tarin's name showed, the message stayed blank).
// The compiler puts the table in the program's own constants (cb1, after the code: blob + const_offset), loaded into
// the BRX register by an LDC c[0x1][Rx + table] shortly before: BRX Ra, imm goes to pc + 8 + table[k] + imm. Entries
// are read until one isn't an instruction of this shader (the end of the table; a word past it that still looks like
// one only adds a harmless case). False: not that shape (the register set some other way, no constants, nothing
// valid) - the caller labels every instruction as before. NXGLUE_DEBUG_TEST=brx_all_labels=1: always every instruction.
// The targets are kept (c->brx) for static_stacks_resolve and struct_blocks; NXGLUE_DEBUG_FEATURE=structure_brx=0: not (such a
// program keeps its stacks and the state machine, as it did before).
// (brx_table_labels) how many registers an instruction may write from its destination field up: the loads with a
// size (LDG LDL LDS LDC: 64 / 128-bit; ALD: its count), 4 for any other load or texture fetch (LD, TEX..), else 1
// (brx_table_ldc) TEXS / TLDS / TLD4S: the exact registers written (Ryujinx EmitTexs, InstTexs / InstTlds /
// InstTld4s), not 4 from Dest. The n written components go in order to Dest, Dest + 1, then Dest2, Dest2 + 1 (RZ:
// none); n is the write mask's count (TLD4S: 2, or 4 with a Dest2). The .F16 forms write Dest and Dest2 only (each
// a packed pair). One game: a one-component TEXS R130 between the LDC and BRX R131.
static bool brx_texs_writes(uint64_t w, int r, bool *is_texs) {
    bool tld4s = (w & 0xff40000000000000ull) == 0xdf00000000000000ull;
    *is_texs = (w & 0xf600000000000000ull) == 0xd000000000000000ull || (w & 0xf600000000000000ull) == 0xd200000000000000ull || tld4s;
    if (!*is_texs) return false;
    int d0 = (int)bits(w, 0, 8), d1 = (int)bits(w, 28, 8);
    if (tld4s ? bits(w, 55, 1) : !bits(w, 59, 1)) return (d0 != RZ && r == d0) || (d1 != RZ && r == d1);  // (.F16)
    int n = tld4s ? (d1 == RZ ? 2 : 4) : __builtin_popcount(texs_mask(w));
    for (int k = 0; k < n; k++) {
        int base = k < 2 ? d0 : d1;
        if (base != RZ && r == base + (k & 1)) return true;
    }
    return false;
}
static int brx_dst_regs(uint64_t w) {
    uint64_t t13 = w & 0xfff8000000000000ull;
    if (t13 == 0xeed0000000000000ull || t13 == 0xef40000000000000ull || t13 == 0xef48000000000000ull || t13 == 0xef90000000000000ull) {
        int size = (int)bits(w, 48, 3);
        return size == 5 ? 2 : size >= 6 ? 4 : 1;
    }
    if (t13 == 0xefd8000000000000ull) return (int)bits(w, 47, 2) + 1;
    int top = (int)(w >> 56);
    if ((top & 0xe0) == 0x80 || (top >= 0xc0 && top <= 0xdf)) return 4;
    return 1;
}
// (brx_table_labels) the cb1 offset of the jump table the BRX at word i reads, -1 if not that shape; *from: the LDC's
// word
static int64_t brx_table_ldc(const uint8_t *code, size_t i, size_t end, size_t *from_out) {
    uint64_t brx = ((const uint64_t *)code)[i];
    int ra = (int)bits(brx, 8, 8);
    if (ra == RZ) return -1;
    // the instruction that set ra: an LDC from cb1 before it, and nothing else writing ra between.
    // - Within 32 straight-line instructions, as before: no more is checked (ACNH pushes an SSY just before the LDC
    //   whose target and SYNCs are in between: a check for branches in would refuse it).
    // - Further back (LAS Recomp's lmem vertex shaders load the table ~80 instructions before the BRX), or with a BRA or EXIT
    //   between (`far`): a write to ra by a wider load below it (brx_dst_regs) counts too, and no branch from
    //   outside may land in (LDC, BRX]. Then every path that reaches the BRX came by the LDC, and nothing on any of
    //   them wrote ra after it. A BRA between leaves the straight line (three games:
    //   `@P BRA` over part of the switch's prologue, to the BRX); its own target is inside
    //   or away, both fine, since its path came by the LDC. So does a BRX between (one game loads two tables, then
    //   dispatches on each): its targets are not branches this check sees, but the caller's cross-check after all
    //   tables are read (brx_cross_check) is.
    // - Any other flow control between: not that shape.
    int64_t table = -1;
    size_t from = 0;
    bool flow = false, far = false;
    for (size_t k = i, seen = 0; k-- > 0 && seen < 256;) {
        if (k % 4 == 0) continue;  // (scheduling words)
        seen++;
        uint64_t w = ((const uint64_t *)code)[k];
        if ((w & 0xfff0000000000020ull) == 0xe240000000000000ull || (w & 0xfff0000000000000ull) == 0xe300000000000000ull ||
            (w & 0xfff0000000000020ull) == 0xe250000000000000ull) {
            flow = true;  // BRA (relative), EXIT, BRX (relative)
            continue;
        }
        if ((w & 0xfff0000000000000ull) >= 0xe200000000000000ull && (w & 0xfff0000000000000ull) <= 0xe350000000000000ull)
            return -1;  // other flow control between: not that shape
        if ((w & 0xfff8000000000000ull) == 0xef90000000000000ull && (int)bits(w, 0, 8) == ra) {  // LDC ra, c[idx][Rx + off]
            if (bits(w, 36, 5) != 1 || bits(w, 48, 3) != 4) return -1;  // (cb1, 32-bit)
            table = (int64_t)bits(w, 20, 16);
            from = k;
            far = seen > 32 || flow;
            break;
        }
        bool texs;
        if (brx_texs_writes(w, ra, &texs)) return -1;  // (TEXS / TLDS / TLD4S: exact, one game keeps its TEXS R13 by a BRX on R15)
        if (texs) continue;
        int d = (int)bits(w, 0, 8);
        if (d == ra) return -1;  // (something else may write ra: unknown)
        if ((seen > 32 || flow) && d < ra && d + brx_dst_regs(w) - 1 >= ra) return -1;
    }
    if (table < 0) return -1;
    for (size_t k = 0; far && k < end; k++) {  // (a branch into (LDC, BRX] from outside would bring another ra)
        uint64_t w = ((const uint64_t *)code)[k];
        if (k % 4 == 0 || ((w & 0xfff0000000000020ull) != 0xe240000000000000ull && (w & 0xfff0000000000020ull) != 0xe290000000000000ull &&
                           (w & 0xfff0000000000020ull) != 0xe2a0000000000000ull && (w & 0xfff0000000000020ull) != 0xe2b0000000000000ull))
            continue;
        if (k > from && k < i && (w & 0xfff0000000000020ull) == 0xe240000000000000ull) continue;  // (a BRA between: came by the LDC)
        int64_t t = norm_target((int64_t)k * 8 + 8 + sbits(w, 20, 24));
        if (t > (int64_t)from * 8 && t <= (int64_t)i * 8) return -1;
    }
    *from_out = from;
    return table;
}
static bool brx_table_labels(Ctx *c, const uint8_t *code, size_t i, size_t end, const uint8_t *blob, size_t const_offset, uint8_t *label) {
    static int all = -1;
    if (all < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:brx_all_labels"); all = e && atoi(e) != 0; }
    // (no constants known: the caller's 0x10000 with no constants' size, exec.c's sentinel. A real const_offset may be
    // past 64 KiB: two games' programs have their tables there. 16 MiB: not a program.)
    if (all || (const_offset == 0x10000 && !maxwell_const_size) || const_offset >= 0x1000000 || const_offset < 0x80) return false;
    uint64_t brx = ((const uint64_t *)code)[i];
    int64_t imm = sbits(brx, 20, 24);
    size_t from = 0;
    int64_t table = brx_table_ldc(code, i, end, &from);
    // the table ends where another BRX's table starts (compiled switches' tables sit back to back in cb1: read on,
    // the first one's walk takes the next one's entries as its own targets, which land in another switch)
    int64_t limit = table + 4 * 256;
    for (size_t k = 0; table >= 0 && k < end; k++) {
        if (k % 4 == 0 || k == i || (((const uint64_t *)code)[k] & 0xfff0000000000000ull) != 0xe250000000000000ull) continue;
        size_t f2;
        int64_t t2 = brx_table_ldc(code, k, end, &f2);
        if (t2 > table && t2 < limit) limit = t2;
    }
    if (table < 0) return false;
    const uint8_t *tab = blob + const_offset + table;
    uint8_t *mark = calloc(end + 4, 1);
    BrxTab tab_ = {i, 0, {0}, false, from};
    int n = 0;
    for (int k = 0; k < (limit - table) / 4; k++) {
        int32_t v;
        memcpy(&v, tab + 4 * k, 4);
        int64_t t = (int64_t)i * 8 + 8 + v + imm;
        if (t < 8 || (t & 7) || (size_t)(t / 8) >= end) break;
        t = norm_target(t);  // (as the BRX itself does at run time)
        if ((size_t)(t / 8) >= end) break;
        if (!mark[t / 8]) tab_.t[tab_.n++] = (uint32_t)t;  // (each target once, in table order)
        mark[t / 8] = 1;
        n++;
    }
    if (n) for (size_t k = 0; k < end; k++) label[k] |= mark[k];
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:structure_brx"); on = !e || atoi(e) != 0; }
    if (n && on) {
        for (int a = 1; a < tab_.n; a++)  // (ascending: the dispatch tests' order)
            for (int b = a; b > 0 && tab_.t[b - 1] > tab_.t[b]; b--) { uint32_t x = tab_.t[b]; tab_.t[b] = tab_.t[b - 1]; tab_.t[b - 1] = x; }
        tab_.ahead = tab_.t[0] / 8 > i;
        c->brx = realloc(c->brx, (c->nbrx + 1) * sizeof *c->brx);
        c->brx[c->nbrx++] = tab_;
    }
    free(mark);
    return n > 0;
}

// NXGLUE_DEBUG_FEATURE=static_stacks=1 (GLSL): the SSY / PBK / PCNT stacks only hold branch targets, and in compiled code
// their contents at each instruction are the same on every path that reaches it. Walk every path from the entry
// with the stacks' contents; where two paths meet (a label) they must agree. Then each SYNC / BRK / CONT has one
// target, and the shader needs no stacks: 48 slots fewer, which spare the registers (or the stack memory) that
// the driver's compiler otherwise spends on them. A BRX whose jump table was read goes on to each of its targets.
// Returns false (keep the stacks) on anything else: any other indirect jump, a call / return, a stack over- or
// underflow, or paths that disagree.
// The three are one stack in the hardware (the CRS stack): a pop unwinds to the latest entry of its kind, and drops
// the entries pushed after it (a BRK out of an SSY region leaves no SSY behind; CONT keeps its PCNT). The state
// machine's separate stacks keep such an entry, which nothing pops again in compiled code.
typedef struct { uint32_t n; uint32_t v[48]; uint8_t k[48]; } StackState;  // (no padding: compared with memcmp)
static unsigned ss_why[8];  // (why a shader kept its stacks: the progress line)
// Once every jump table is read: a read table's target that lands in another BRX's (LDC, BRX] from outside it would
// reach that BRX without its table load (brx_table_ldc's far check sees BRA / SSY / PBK / PCNT only). False: then
// the program is taken as with an unknown table (every instruction a label, no tables).
static bool brx_cross_check(const BrxTab *brx, int nbrx) {
    for (int a = 0; a < nbrx; a++)
        for (int b = 0; b < nbrx; b++) {
            if (a == b || (brx[a].at > brx[b].ldc && brx[a].at < brx[b].at)) continue;  // (from inside: came by the LDC)
            for (int j = 0; j < brx[a].n; j++)
                if (brx[a].t[j] > brx[b].ldc * 8 && brx[a].t[j] <= brx[b].at * 8) return false;
        }
    return true;
}
static const BrxTab *brx_tab(const BrxTab *brx, int nbrx, size_t i) {
    for (int k = 0; k < nbrx; k++) if (brx[k].at == i) return &brx[k];
    return NULL;
}
static bool static_stacks_resolve(const uint64_t *code, size_t end, const uint8_t *label, uint32_t *pop_target,
                                  const BrxTab *brx, int nbrx) {
    int why = 0;  // 1 jump to no label, 2 paths disagree, 3 overflow, 4 call / indirect, 5 pop of empty, 6 pop target differs
    // Up to SK stack states per label (NXGLUE_DEBUG_TUNE=stack_states, default 4; 1: the paths that meet must agree). Two
    // paths may meet with different stacks: one left an SSY region by a BRA and keeps its entry, which a later BRK
    // unwinds (one game). Each state is walked on; what has to hold is that every pop still has
    // one target (pop_target: why 6). States are kept at labels only (li: a label's first slot).
    static int sk = -1;
    if (sk < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:stack_states"); sk = e ? atoi(e) : 4; if (sk < 1) sk = 1; if (sk > 16) sk = 16; }
    const size_t SK = (size_t)sk;
    uint32_t *li = malloc((end + 1) * sizeof *li), nl = 0;
    for (size_t e = 0; e <= end; e++) li[e] = e < end && label[e] ? nl++ : UINT32_MAX;
    StackState *at = calloc((size_t)nl * SK + 1, sizeof *at);
    uint8_t *seen = calloc(end + 1, 1);  // (states kept at each label)
    size_t *work = malloc(((size_t)nl * SK + 1) * sizeof *work);  // (label word * SK + its state)
    size_t nwork = 0;
    bool ok = true;
#define ENQ(idx, st) do { size_t e_ = (idx); \
        if (e_ >= end || !label[e_]) { ok = false; why = 1; break; } \
        StackState *a_ = &at[(size_t)li[e_] * SK]; \
        bool dup_ = false; \
        for (size_t q_ = 0; q_ < seen[e_] && !dup_; q_++) dup_ = !memcmp(&a_[q_], (st), sizeof(StackState)); \
        if (dup_) break; \
        if (seen[e_] >= SK) { ok = false; why = 2; break; } \
        a_[seen[e_]] = *(st); work[nwork++] = e_ * SK + seen[e_]; seen[e_]++; } while (0)
    StackState s0 = {0};
    ENQ(1, &s0);
    while (ok && nwork) {
        size_t wi = work[--nwork], i = wi / SK;
        StackState s = at[(size_t)li[i] * SK + wi % SK];
        for (bool first = true; ok; first = false, i++) {
            if (i % 4 == 0) continue;
            if (i >= end) break;                                   // past the last instruction: the end
            if (!first && label[i]) { ENQ(i, &s); break; }        // falls into a label: a meeting point
            uint64_t w = code[i];
            uint64_t top12 = w & 0xfff0000000000000ull;
            int pr = (int)bits(w, 16, 3);
            bool prn = bits(w, 19, 1);
            int k = top12 == 0xe290000000000000ull ? 0 : top12 == 0xe2a0000000000000ull ? 1 : top12 == 0xe2b0000000000000ull ? 2 : -1;
            if (k >= 0 && !(w & 0x20)) {                           // SSY / PBK / PCNT: push (never predicated)
                int nk = 0;
                for (uint32_t j = 0; j < s.n; j++) nk += s.k[j] == k;
                if (nk >= 16) { ok = false; why = 3; break; }
                s.k[s.n] = (uint8_t)k;
                s.v[s.n++] = norm_target((int64_t)(i * 8) + 8 + sbits(w, 20, 24));
                continue;
            }
            if ((pr == PT && prn) || flow_never(w)) continue;      // @!PT: never runs
            bool guarded = !(pr == PT && !prn) || cc_tested(w);   // (a flag test: conditional too)
            const BrxTab *bt = top12 == 0xe250000000000000ull && !(w & 0x20) ? brx_tab(brx, nbrx, i) : NULL;
            if (bt) {                                              // BRX with a known table: each target
                for (int k = 0; k < bt->n && ok; k++) ENQ(bt->t[k] / 8, &s);
                if (!guarded) break;
                continue;
            }
            if (top12 == 0xe200000000000000ull || top12 == 0xe210000000000000ull || top12 == 0xe250000000000000ull ||
                top12 == 0xe260000000000000ull || top12 == 0xe270000000000000ull || top12 == 0xe280000000000000ull ||
                top12 == 0xe310000000000000ull || top12 == 0xe320000000000000ull) { ok = false; why = 4; break; }  // JMP JMX BRX CAL PRET PLONGJMP LONGJMP RET
            if ((w & 0xfff0000000000020ull) == 0xe240000000000000ull) {  // BRA
                ENQ(norm_target((int64_t)(i * 8) + 8 + sbits(w, 20, 24)) / 8, &s);
                if (!guarded) break;
                continue;
            }
            if (top12 == 0xe300000000000000ull) { if (!guarded) break; continue; }  // EXIT
            int pk = (w & 0xfff8000000000000ull) == 0xf0f8000000000000ull ? 0 : top12 == 0xe340000000000000ull ? 1 :
                     top12 == 0xe350000000000000ull ? 2 : -1;      // SYNC / BRK / CONT
            if (pk >= 0) {
                int top = (int)s.n - 1;
                while (top >= 0 && s.k[top] != pk) top--;
                if (top < 0) { ok = false; why = 5; break; }
                uint32_t tgt = s.v[top];
                if (pop_target[i] && pop_target[i] != tgt) { ok = false; why = 6; break; }
                pop_target[i] = tgt;
                StackState t = s;
                t.n = (uint32_t)(pk == 2 ? top + 1 : top);          // (CONT keeps the loop's entry; the unwound slots
                for (uint32_t j = t.n; j < s.n; j++) { t.k[j] = 0; t.v[j] = 0; }  //  are cleared: states are compared whole)
                ENQ(tgt / 8, &t);
                if (!guarded) break;
                continue;
            }
        }
    }
#undef ENQ
    free(at); free(seen); free(work); free(li);
    if (!ok) ss_why[why & 7]++;
    return ok;
}

// NXGLUE_DEBUG_FEATURE=structure=1 (GLSL, with static stacks): the branches as structured code instead of the `switch (pc)`
// state machine, so the driver's compiler sees where each value is live. A port of the scope nesting in Ryujinx's
// shader translator (Ryujinx.Graphics.Shader/StructuredIr/StructuredProgramContext.cs, MIT, Copyright (c) Ryujinx
// Team and Contributors): the blocks in program order; a block reached by a later block's branch opens a do-while
// up to that block (whose branch condition is the loop's), and a forward branch that lands inside the current scope
// opens an `if (!cond)` up to its target. Where Ryujinx would need a goto (its GotoElimination pass, not ported) the
// shader keeps the state machine. EXIT is `break` out of the outer do { } while (false), through the loops via
// exit_now. The instructions are emitted in the same order as by the state machine (same side effects).
//
// A BRX with a known table (c->brx) becomes blocks without instructions that branch on brx_t<k>, the target it
// computed (0 while no dispatch is under way). All targets after the BRX (`ahead`, the usual compiled switch): the
// BRX's block EXITs when the value is none of the targets (brx_t<k> = 1; the state machine's `default:`), then goes
// to a test placed just before the first target; the test before each target but the last skips on to the next one
// while brx_t<k> is past it, and each target's block clears brx_t<k>. So every case is an if in program order, and a
// case that falls into the next one still does (the test sees 0). A table that names an earlier block: a chain of
// compares after the BRX (`brx_t<k> == target` branches there; none: EXIT). The chain makes crossing gotos, which
// GotoElimination nests in a loop that keeps every register live around it; the tests don't.
enum { TERM_NONE, TERM_BRANCH, TERM_EXIT };
enum { BRX_NONE, BRX_EQ, BRX_PAST, BRX_NOT_FOUND, BRX_ANY };  // SBlock.brx_test: brx_t<k> == / > cmp, == 1, != 0
typedef struct {
    size_t first, last;   // instruction words [first, last] (a BRX's tests: none, SIZE_MAX)
    int term;             // TERM_*
    int pr; bool prn;     // its predicate (PT, false: unconditional)
    int target;           // TERM_BRANCH: block index
    uint8_t brx_test;     // BRX_*: the condition is that test of brx_t<brx_k> (BRX_EQ: and the predicate)
    bool vtarget;         // target is a block index already (a test's next test)
    int brx_k;
    uint32_t brx_cmp;
    bool cct;             // its BRA / EXIT also tests the flags (ccb, set at the block's end); (last: the initializers)
} SBlock;
static bool sb_always(const SBlock *b) { return b->pr == PT && !b->prn && !b->brx_test && !b->cct; }  // (an unconditional end)
static SBlock sb_test(int test, int k, uint32_t cmp, int term) {
    SBlock v = {SIZE_MAX, SIZE_MAX, term, PT, false, -1, (uint8_t)test, false, k, cmp};
    return v;
}
// The blocks of a shader whose stacks were resolved (pop_target): false if one can't be described here.
static bool struct_blocks(const uint64_t *code, size_t end, const uint8_t *label, const uint32_t *pop_target,
                          const BrxTab *brx, int nbrx, SBlock **out, int *nout, int **blk_of_out) {
    int *blk_of = malloc((end + 1) * sizeof *blk_of);
    size_t extra = 0;
    for (int k = 0; k < nbrx; k++) extra += (size_t)brx[k].n + 2;
    SBlock *b = calloc(end + 2 + extra, sizeof *b);
    int *pend = malloc((nbrx + 1) * sizeof *pend);  // per `ahead` BRX: the block whose branch goes to its next test
    for (int k = 0; k < nbrx; k++) pend[k] = -1;
    int nb = 0;
    bool cut = true;  // the next instruction starts a block
    for (size_t i = 0; i < end; i++) {
        if (i % 4 == 0) { blk_of[i] = -1; continue; }
        if (cut || label[i]) {
            if (nb && b[nb - 1].first != SIZE_MAX) b[nb - 1].last = (i - 1) % 4 ? i - 1 : i - 2;  // (its last instruction, not a scheduling word)
            for (int k = 0; k < nbrx; k++) {  // the tests before a target of an `ahead` BRX
                if (!brx[k].ahead || pend[k] < 0) continue;
                int j = 0;
                while (j < brx[k].n && brx[k].t[j] != i * 8) j++;
                if (j == brx[k].n) continue;
                b[pend[k]].target = nb;
                pend[k] = -1;
                if (j + 1 < brx[k].n) { pend[k] = nb; b[nb] = sb_test(BRX_PAST, k, brx[k].t[j], TERM_BRANCH); b[nb].vtarget = true; nb++; }
            }
            b[nb] = (SBlock){i, i, TERM_NONE, PT, false, -1, BRX_NONE, false, -1, 0};
            nb++;
            cut = false;
        }
        blk_of[i] = nb - 1;
        uint64_t w = code[i], top12 = w & 0xfff0000000000000ull;
        int pr = (int)bits(w, 16, 3);
        bool prn = bits(w, 19, 1);
        bool is_bra = (w & 0xfff0000000000020ull) == 0xe240000000000000ull;
        bool is_pop = (w & 0xfff8000000000000ull) == 0xf0f8000000000000ull || top12 == 0xe340000000000000ull ||
                      top12 == 0xe350000000000000ull;
        bool is_exit = top12 == 0xe300000000000000ull;
        bool is_brx = top12 == 0xe250000000000000ull;
        if (!is_bra && !is_pop && !is_exit && !is_brx) continue;
        if ((pr == PT && prn) || flow_never(w)) continue;  // never runs
        SBlock *k = &b[nb - 1];
        if (is_brx) {  // the block ends at the BRX; then its tests
            const BrxTab *t = (w & 0x20) ? NULL : brx_tab(brx, nbrx, i);
            if (!t) { free(b); free(blk_of); free(pend); return false; }  // (no table: even unreachable, it can't be placed)
            int kk = (int)(t - brx);
            k->last = i;
            if (t->ahead) {
                k->term = TERM_EXIT; k->brx_test = BRX_NOT_FOUND; k->brx_k = kk;
                pend[kk] = nb;
                b[nb] = sb_test(BRX_ANY, kk, 0, TERM_BRANCH); b[nb].vtarget = true; nb++;
            } else {
                for (int j = 0; j < t->n; j++) {
                    if (j) { b[nb] = sb_test(BRX_NONE, kk, 0, TERM_NONE); k = &b[nb++]; }
                    k->pr = pr; k->prn = prn; k->term = TERM_BRANCH; k->target = (int)(t->t[j] / 8);
                    k->brx_test = BRX_EQ; k->brx_k = kk; k->brx_cmp = t->t[j];
                }
                b[nb] = sb_test(BRX_NONE, kk, 0, TERM_EXIT); b[nb].pr = pr; b[nb].prn = prn; nb++;
            }
            cut = true;
            continue;
        }
        k->pr = pr; k->prn = prn; k->cct = (is_bra || is_exit) && cc_tested(w);
        k->term = is_exit ? TERM_EXIT : TERM_BRANCH;
        k->target = is_bra ? (int)(norm_target((int64_t)(i * 8) + 8 + sbits(w, 20, 24)) / 8) : is_pop ? (int)(pop_target[i] / 8) : -1;
        cut = true;
    }
    if (nb && b[nb - 1].first != SIZE_MAX) b[nb - 1].last = (end - 1) % 4 ? end - 1 : end - 2;
    bool ok = true;
    for (int k = 0; k < nbrx; k++) if (pend[k] >= 0) ok = false;  // (a target never reached: not placed)
    free(pend);
    for (int k = 0; k < nb && ok; k++) {  // targets: word -> block (a target starts a block: it is a label)
        if (b[k].term != TERM_BRANCH || b[k].vtarget) continue;
        int w = b[k].target;
        if (w < 0 || (size_t)w >= end || blk_of[w] < 0 || b[blk_of[w]].first != (size_t)w) ok = false;
        else b[k].target = blk_of[w];
    }
    if (!ok) { free(b); free(blk_of); return false; }
    *out = b; *nout = nb; *blk_of_out = blk_of;
    return true;
}
// ---- the structured program (a port of Ryujinx.Graphics.Shader/StructuredIr: StructuredProgramContext's scope
// nesting and GotoElimination, MIT, Copyright (c) Ryujinx Team and Contributors; "Taming Control Flow: A
// Structured Approach to Eliminating Goto Statements", Erosa & Hendren). Built on block indices before any
// instruction is emitted; the blocks' GLSL is emitted afterwards in program order (the same side effects) and
// printed into the tree. EXIT is a goto to a label at the end of main.
enum { A_MAIN, A_IF, A_ELSE, A_DOWHILE, A_CODE, A_ASSIGN, A_GOTO, A_BREAK, A_CONTINUE };
typedef struct ANode ANode;
struct ANode {
    int kind;
    ANode *parent, *prev, *next, *first, *last;
    char *cond;    // IF / DOWHILE: the condition; ASSIGN: its value
    int var;       // ASSIGN: g<var>
    int block;     // CODE: the block
    ANode *all;    // (every node, to free)
};
typedef struct { ANode *go, *label; char *cond; bool is_loop, uncond; } GotoStmt;
typedef struct {
    Ctx *c; SBlock *b; int nb;
    ANode *main, *cur, *nodes;
    struct { ANode *blk; int end, loop_end; } stack[256]; int depth;
    int cur_end, loop_end;
    uint8_t *loop_tail;
    int **preds; int *npreds;
    ANode **label_of;  // per block (+ the end): its goto variable's reset (the label), or NULL
    int *var_of;
    int nvars;
    GotoStmt *gotos; int ngotos, capgotos;
    bool fail;
    Str *text;         // per block: its GLSL
} Ast;

static char *a_fmt(const char *fmt, ...) {
    va_list ap, ap2; va_start(ap, fmt); va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap); va_end(ap);
    char *r = malloc(n + 1);
    vsnprintf(r, n + 1, fmt, ap2); va_end(ap2);
    return r;
}
static char *a_strdup(const char *s) { return a_fmt("%s", s); }
static ANode *a_new(Ast *a, int kind) {
    ANode *n = calloc(1, sizeof *n);
    n->kind = kind; n->all = a->nodes; a->nodes = n;
    return n;
}
static bool a_is_block(const ANode *n) { return n && (n->kind <= A_DOWHILE); }
static void a_unlink(ANode *n) {
    ANode *p = n->parent;
    if (!p) return;
    if (n->prev) n->prev->next = n->next; else p->first = n->next;
    if (n->next) n->next->prev = n->prev; else p->last = n->prev;
    n->parent = n->prev = n->next = NULL;
}
static void a_add(ANode *p, ANode *n) {  // append
    n->parent = p; n->prev = p->last; n->next = NULL;
    if (p->last) p->last->next = n; else p->first = n;
    p->last = n;
}
static void a_add_first(ANode *p, ANode *n) {
    n->parent = p; n->prev = NULL; n->next = p->first;
    if (p->first) p->first->prev = n; else p->last = n;
    p->first = n;
}
static void a_add_before(ANode *ref, ANode *n) {
    ANode *p = ref->parent;
    n->parent = p; n->next = ref; n->prev = ref->prev;
    if (ref->prev) ref->prev->next = n; else p->first = n;
    ref->prev = n;
}
static void a_add_after(ANode *ref, ANode *n) {
    ANode *p = ref->parent;
    n->parent = p; n->prev = ref; n->next = ref->next;
    if (ref->next) ref->next->prev = n; else p->last = n;
    ref->next = n;
}
static int a_level(const ANode *n) { int l = 0; for (; n; n = n->parent) l++; return l; }

// conditions are GLSL text; the combinations keep a recognisable shape (Ryujinx compares its condition trees)
static char *c_inverse(const char *s) {
    size_t n = strlen(s);
    if (n > 3 && s[0] == '!' && s[1] == '(' && s[n - 1] == ')') {  // !(x) -> x, when the parentheses are one group
        int d = 0; bool one = true;
        for (size_t i = 1; i < n; i++) { if (s[i] == '(') d++; else if (s[i] == ')') { d--; if (d == 0 && i != n - 1) one = false; } }
        if (one) return a_fmt("%.*s", (int)(n - 3), s + 2);
    }
    if (!strcmp(s, "true")) return a_strdup("false");
    if (!strcmp(s, "false")) return a_strdup("true");
    return a_fmt("!(%s)", s);
}
static bool c_contains(const char *cond, const char *op, const char *x) {  // ContainsCondComb
    char *pat = a_fmt(") %s (%s)", op, x);
    bool r = strstr(cond, pat) != NULL;
    free(pat); return r;
}
static void c_combine(char **cond, const char *op, const char *x) { char *n = a_fmt("(%s) %s (%s)", *cond, op, x); free(*cond); *cond = n; }

static const char *a_pred(Ast *a, const SBlock *b, bool negate, char *buf) {  // the branch's condition (buf: 64)
    switch (b->brx_test) {
    case BRX_EQ:
        if (b->pr == PT && !b->prn) snprintf(buf, 64, "brx_t%d %s 0x%xu", b->brx_k, negate ? "!=" : "==", b->brx_cmp);
        else snprintf(buf, 64, "%s(%s && brx_t%d == 0x%xu)", negate ? "!" : "", pred(a->c, b->pr, b->prn, alloca(16)), b->brx_k, b->brx_cmp);
        return buf;
    case BRX_PAST: snprintf(buf, 64, negate ? "brx_t%d <= 0x%xu" : "brx_t%d > 0x%xu", b->brx_k, b->brx_cmp); return buf;
    case BRX_NOT_FOUND: snprintf(buf, 64, "brx_t%d %s 1u", b->brx_k, negate ? "!=" : "=="); return buf;
    case BRX_ANY: snprintf(buf, 64, "brx_t%d %s 0u", b->brx_k, negate ? "==" : "!="); return buf;
    }
    if (b->cct) {  // predicate && flag test
        if (b->pr == PT && !b->prn) snprintf(buf, 64, negate ? "!ccb" : "ccb");
        else snprintf(buf, 64, "%s(%s && ccb)", negate ? "!" : "", pred(a->c, b->pr, b->prn, alloca(16)));
        return buf;
    }
    if (b->pr == PT && !b->prn) return negate ? "false" : "true";
    snprintf(buf, 32, "%s", pred(a->c, b->pr, negate ? !b->prn : b->prn, alloca(16)));
    return buf;
}
static void a_push(Ast *a, ANode *blk, int end) {
    if (a->depth >= 256) { a->fail = true; return; }
    a->stack[a->depth].blk = a->cur; a->stack[a->depth].end = a->cur_end; a->stack[a->depth].loop_end = a->loop_end; a->depth++;
    a_add(a->cur, blk);
    a->cur = blk; a->cur_end = end;
    if (blk->kind == A_DOWHILE) a->loop_end = end;
}
static ANode *a_label(Ast *a, int bi) {  // GetGotoTempAsg: the variable for jumps to block bi, and its reset (the label)
    if (a->label_of[bi]) return a->label_of[bi];
    ANode *n = a_new(a, A_ASSIGN);
    n->var = a->nvars++; n->cond = a_strdup("false");
    a->label_of[bi] = n;
    return n;
}
static void a_place_label(Ast *a, ANode *lab) { if (!lab->parent) a_add(a->cur, lab); }  // AddGotoTempReset
static void a_goto(Ast *a, int target, const char *cond, bool is_loop, bool uncond) {
    ANode *lab = a_label(a, target);
    ANode *as = a_new(a, A_ASSIGN); as->var = lab->var; as->cond = a_strdup(cond); a_add(a->cur, as);
    ANode *go = a_new(a, A_GOTO); a_add(a->cur, go);
    if (a->ngotos == a->capgotos) { a->capgotos = a->capgotos ? a->capgotos * 2 : 16; a->gotos = realloc(a->gotos, a->capgotos * sizeof *a->gotos); }
    a->gotos[a->ngotos++] = (GotoStmt){go, lab, a_fmt("g%d", lab->var), is_loop, uncond};
}
static void a_enter(Ast *a, int bi) {
    while (a->depth && a->cur_end == bi) {
        a->depth--; a->cur = a->stack[a->depth].blk; a->cur_end = a->stack[a->depth].end; a->loop_end = a->stack[a->depth].loop_end;
    }
    if (bi >= a->nb) return;
    if (a->label_of[bi]) a_place_label(a, a->label_of[bi]);
    // LookForDoWhileStatements: the predecessors at or after this block, latest first
    bool done = false;
    for (;;) {
        int p = -1;
        for (int k = 0; k < a->npreds[bi]; k++) {
            int q = a->preds[bi][k];
            if (q >= bi && q > p && !(done && a->loop_tail[q])) p = q;
        }
        if (p < 0) break;
        if (p < a->cur_end && !done) {
            char cb[64];
            ANode *dw = a_new(a, A_DOWHILE); dw->cond = a_strdup(a_pred(a, &a->b[p], false, cb));
            a_push(a, dw, p + 1);
            a->loop_tail[p] = 1;
            done = true;
            continue;  // (the next one, if any, needs a goto)
        }
        a_place_label(a, a_label(a, bi));
        break;
    }
    ANode *code = a_new(a, A_CODE); code->block = bi; a_add(a->cur, code);
}
static void a_leave(Ast *a, int bi) {
    SBlock *b = &a->b[bi];
    char cb[64];
    if (b->term == TERM_EXIT) { a_goto(a, a->nb, a_pred(a, b, false, cb), false, sb_always(b)); return; }
    if (b->term != TERM_BRANCH) return;
    int tgt = b->target;
    bool in_range = tgt < a->cur_end || (tgt == a->cur_end && tgt < a->loop_end);
    bool is_loop = tgt <= bi;
    if (in_range && !is_loop) {
        ANode *ifb = a_new(a, A_IF); ifb->cond = a_strdup(a_pred(a, b, true, cb));
        a_push(a, ifb, tgt);
    } else if (!a->loop_tail[bi]) a_goto(a, tgt, a_pred(a, b, false, cb), is_loop, sb_always(b));
}

// ---- GotoElimination
static bool g_directly_related(ANode *l, ANode *r, int ll, int rl) {
    if (ll == rl) return false;
    ANode *blk = ll > rl ? l : r, *other = ll > rl ? r : l;
    int bl = ll > rl ? ll : rl, ol = ll > rl ? rl : ll;
    while (bl >= ol) { if (blk == other) return true; blk = blk->parent; bl--; }
    return false;
}
static bool g_indirectly_related(ANode *l, ANode *r, int ll, int rl) { return !(l == r || g_directly_related(l, r, ll, rl)); }
static ANode *g_enclose(Ast *a, ANode *block, int type, const char *cond, ANode *first, ANode *last) {
    if (first == last) return NULL;
    char *c = cond ? (type == A_IF ? c_inverse(cond) : a_strdup(cond)) : NULL;
    if (first && first->next == last && first->kind == type && a_is_block(first) &&
        ((!c && !first->cond) || (c && first->cond && !strcmp(c, first->cond)))) { free(c); return first; }
    ANode *nb = a_new(a, type); nb->cond = c;
    if (!first) { a->fail = true; return NULL; }
    a_add_before(first, nb);
    while (first != last) {
        if (!first) { a->fail = true; return nb; }
        ANode *nx = first->next;
        a_unlink(first); a_add(nb, first);
        first = nx;
    }
    (void)block;
    return nb;
}
static void g_single(Ast *a, GotoStmt *s, int kind) {  // EncloseSingleInst: if (g) break / continue
    ANode *ifb = a_new(a, A_IF); ifb->cond = a_strdup(s->cond);
    a_add_after(s->go, ifb);
    a_add_first(ifb, a_new(a, kind));
}
static ANode *g_enclose_dowhile(Ast *a, GotoStmt *s, ANode *block, ANode *first) {
    if (block->kind == A_DOWHILE && first == block->first) {
        if (s->go->next || strcmp(block->cond, s->cond)) g_single(a, s, A_CONTINUE);
        if (!c_contains(block->cond, "||", s->cond)) c_combine(&block->cond, "||", s->cond);
        return block;
    }
    return g_enclose(a, block, A_DOWHILE, s->cond, first, s->go);
}
static int g_path(ANode *top, ANode *bottom, ANode **out, int max) {  // BackwardsPath: bottom up to (not) top
    int n = 0;
    for (ANode *b = bottom; b && b != top; b = b->parent) { if (n >= max) return -1; out[n++] = b; }
    return n;
}
static void g_lift(Ast *a, GotoStmt *s) {
    ANode *block = s->go->parent, *path[256];
    int n = g_path(block, s->label->parent, path, 256);
    if (n <= 0) { a->fail = true; return; }
    ANode *lfs = path[n - 1];
    if (lfs->kind == A_ELSE) { lfs = lfs->prev; if (!lfs || lfs->kind != A_IF) { a->fail = true; return; } }
    ANode *nb = g_enclose_dowhile(a, s, block, lfs);
    if (!nb) { a->fail = true; return; }
    a_unlink(s->go); a_add_first(nb, s->go);
    s->is_loop = false;
}
static void g_move_outward(Ast *a, GotoStmt *s, int g_level, int l_level) {
    ANode *origin = s->go->parent, *block = origin, *loop = origin;
    int loop_level = g_level;
    while (loop_level > l_level && !a->fail) {
        ANode *child = loop;
        loop = loop->parent; loop_level--;
        if (child->kind == A_DOWHILE) {
            g_single(a, s, A_BREAK);
            a_unlink(s->go); a_add_after(child, s->go);
            block = loop; g_level = loop_level;
        }
    }
    bool try_else = s->uncond && origin->kind == A_IF;
    while (g_level > l_level && !a->fail) {
        g_enclose(a, block, A_IF, s->cond, s->go->next, NULL);
        a_unlink(s->go);
        ANode *child = block;
        if (child->next && child->next->kind == A_ELSE) child = child->next;
        block = block->parent;
        a_add_after(child, s->go);
        g_level--;
        if (try_else && child == origin) {
            ANode *lb = s->label->parent;
            ANode *last = block == lb && !s->is_loop ? s->label : NULL;
            ANode *nb = g_enclose(a, block, A_ELSE, NULL, s->go->next, last);
            if (nb) { a_unlink(s->go); a_add_after(nb, s->go); }
        }
    }
}
static void g_move_inward(Ast *a, GotoStmt *s) {
    ANode *block = s->go->parent, *path[256];
    int n = g_path(block, s->label->parent, path, 256);
    if (n < 0) { a->fail = true; return; }
    for (int k = n - 1; k >= 0 && !a->fail; k--) {
        ANode *child = path[k], *last = child;
        if (child->kind == A_IF) {
            if (!c_contains(child->cond, "||", s->cond)) c_combine(&child->cond, "||", s->cond);
        } else if (child->kind == A_ELSE) {
            ANode *ifb = child->prev;
            if (!ifb || ifb->kind != A_IF) { a->fail = true; return; }
            char *inv = c_inverse(s->cond);
            if (!c_contains(ifb->cond, "&&", inv)) c_combine(&ifb->cond, "&&", inv);
            free(inv);
            last = ifb;
        }
        g_enclose(a, block, A_IF, s->cond, s->go->next, last);
        a_unlink(s->go); a_add_first(child, s->go);
        block = child;
    }
}
static void g_eliminate(Ast *a) {
    for (int k = a->ngotos - 1; k >= 0 && !a->fail; k--) {
        GotoStmt *s = &a->gotos[k];
        if (!s->label->parent) { a->fail = true; return; }
        ANode *gb = s->go->parent, *lb = s->label->parent;
        int gl = a_level(gb), ll = a_level(lb);
        if (g_indirectly_related(gb, lb, gl, ll)) {
            ANode *dr = gb; int drl = gl;
            do { dr = dr->parent; drl--; if (!dr) { a->fail = true; return; } } while (!g_directly_related(dr, lb, drl, ll));
            g_move_outward(a, s, gl, drl);
            gb = dr; gl = drl;
            if (s->go->prev && s->go->prev->kind == A_ELSE) {
                ANode *eb = s->go->prev;
                lb = s->label->parent; ll = a_level(lb);
                if (!g_indirectly_related(eb, lb, gl + 1, ll)) s->is_loop = true;
            }
        }
        if (a->fail) return;
        if (g_directly_related(gb, lb, gl, ll)) {
            if (gl > ll) g_move_outward(a, s, gl, ll);
            else { if (s->is_loop) g_lift(a, s); if (!a->fail) g_move_inward(a, s); }
        }
        if (a->fail) return;
        gb = s->go->parent;
        if (s->is_loop) g_enclose_dowhile(a, s, gb, s->label);
        else g_enclose(a, gb, A_IF, s->cond, s->go->next, s->label);
        a_unlink(s->go);
    }
}
static void a_print(Ast *a, ANode *n, Str *o, int ind) {
    for (; n && !a->fail; n = n->next) {
        switch (n->kind) {
        case A_CODE: { Str *t = &a->text[n->block]; if (t->buf) sp(o, "%s", t->buf); break; }
        case A_ASSIGN: sp(o, "%*sg%d = %s;\n", ind, "", n->var, n->cond); break;
        case A_BREAK: sp(o, "%*sbreak;\n", ind, ""); break;
        case A_CONTINUE: sp(o, "%*scontinue;\n", ind, ""); break;
        case A_IF: sp(o, "%*sif (%s) {\n", ind, "", n->cond); a_print(a, n->first, o, ind + 2); sp(o, "%*s}\n", ind, ""); break;
        case A_ELSE: sp(o, "%*selse {\n", ind, ""); a_print(a, n->first, o, ind + 2); sp(o, "%*s}\n", ind, ""); break;
        case A_DOWHILE: sp(o, "%*sdo {\n", ind, ""); a_print(a, n->first, o, ind + 2); sp(o, "%*s} while (%s);\n", ind, "", n->cond); break;
        default: a->fail = true;  // (a goto left over)
        }
    }
}
static void ast_free(Ast *a) {
    if (!a) return;
    for (ANode *n = a->nodes, *nx; n; n = nx) { nx = n->all; free(n->cond); free(n); }
    for (int k = 0; k < a->ngotos; k++) free(a->gotos[k].cond);
    for (int k = 0; k <= a->nb; k++) { free(a->preds[k]); free(a->text[k].buf); }
    free(a->gotos); free(a->preds); free(a->npreds); free(a->loop_tail); free(a->label_of); free(a->var_of); free(a->text); free(a);
}
// The structured program of the blocks, or NULL (then the state machine)
static Ast *ast_build(Ctx *c, SBlock *b, int nb) {
    Ast *a = calloc(1, sizeof *a);
    a->c = c; a->b = b; a->nb = nb;
    a->main = a->cur = a_new(a, A_MAIN);
    a->cur_end = a->loop_end = nb;
    a->loop_tail = calloc(nb + 1, 1);
    a->preds = calloc(nb + 1, sizeof *a->preds); a->npreds = calloc(nb + 1, sizeof *a->npreds);
    a->label_of = calloc(nb + 1, sizeof *a->label_of); a->var_of = calloc(nb + 1, sizeof *a->var_of);
    a->text = calloc(nb + 1, sizeof *a->text);
    for (int k = 0; k < nb; k++) {
        int succ[2], ns = 0;
        bool falls = !(b[k].term != TERM_NONE && sb_always(&b[k]));
        if (falls && k + 1 < nb) succ[ns++] = k + 1;
        if (b[k].term == TERM_BRANCH) succ[ns++] = b[k].target;
        for (int j = 0; j < ns; j++) {
            int t = succ[j];
            a->preds[t] = realloc(a->preds[t], (a->npreds[t] + 1) * sizeof(int));
            a->preds[t][a->npreds[t]++] = k;
        }
    }
    for (int k = 0; k < nb && !a->fail; k++) { a_enter(a, k); a_leave(a, k); }
    a_enter(a, nb);
    if (a->label_of[nb]) a_add(a->main, a->label_of[nb]);  // the end (EXIT's label)
    if (!a->fail) g_eliminate(a);
    for (ANode *n = a->nodes; n && !a->fail; n = n->all) if (n->kind == A_GOTO && n->parent) a->fail = true;
    if (a->fail) { ast_free(a); return NULL; }
    return a;
}

// ------------------------------------------------------------------ global memory address sources (GLSL)
// NXGLUE_DEBUG_FEATURE=gmem_ssbo (maxwell_gmem_ssbo): which LDG reads a storage buffer the game bound - its address is the slot's
// descriptor (driver constants c0[0x110 + 16 * slot] vertex, c0[0x510 + 16 * slot] fragment) plus an offset - so it
// can read that range as its own storage buffer instead of the whole heap (or, without a heap import, instead of the
// copies' table lookup, gfind). The idea is Ryujinx's GlobalToStorage pass (Ryujinx.Graphics.Shader, MIT, Copyright (c)
// Ryujinx Team and Contributors), the descriptor windows kirikae's (crates/maxwell/src/translate.rs storage_window,
// MIT/Apache-2.0); written here as a forward dataflow over the program's blocks: each register is a constant, a
// constant buffer word plus a constant, a word plus something unknown, or unknown; blocks join by meet. SYNC / BRK /
// CONT go where the statically resolved stacks say (else to every SSY / PBK / PCNT target), a BRX to its jump table's
// targets (else to every instruction). A guarded write is a join with the old value, except that the same guard reads
// it back and the opposite guard (no predicate written between) completes it. Sound by construction for the
// instructions modelled; every other one makes the registers it writes unknown.

enum { GV_TOP, GV_BOT, GV_CONST, GV_CB, GV_CBD };  // CB: cb word + c; CBD: cb word + something unknown
typedef struct { uint8_t k, cb; uint16_t off; int32_t c; } GV;

enum { GT_A, GT_A_LO, GT_B, GT_C, GT_AU };  // a: storage descriptor (lo + hi); a_lo: only the low word traced; b: another
// constant buffer word; c: anything else; au: (compute) a uniform buffer descriptor c0[0x210 + 16 * i] (slot 16 + i)
typedef struct {
    uint32_t pc;
    uint8_t kind;   // 0 LDG 1 STG 2 ATOM 3 RED 4 LD 5 ST
    uint8_t cls;    // GT_*
    int8_t slot;    // (a) descriptor slot
    bool dyn;       // (a) register offset (else constant: off_c)
    int32_t off_c;
    uint8_t cb; uint16_t cboff;  // (b) the word
} GtAcc;

typedef struct {
    GtAcc *acc; int nacc;
    bool brx, size_read;  // (brx: a BRX without a known table: every instruction a target)
    int brx_tab;          // BRX with their jump tables read
    bool stacks;          // the SYNC / BRK / CONT targets resolved (else every pop goes to every push target)
    int nblocks;
} GtResult;

static inline uint64_t gt_bits(uint64_t w, int lo, int n) { return (w >> lo) & ((1ull << n) - 1); }
static inline int64_t gt_sbits(uint64_t w, int lo, int n) {
    int64_t v = (int64_t)gt_bits(w, lo, n);
    return (v & (1ll << (n - 1))) ? v - (1ll << n) : v;
}
#define GT_M(v, m) ((w & (uint64_t)(m)) == (uint64_t)(v))

static inline GV gv_bot(void) { GV v = {GV_BOT, 0, 0, 0}; return v; }
static inline GV gv_const(int32_t c) { GV v = {GV_CONST, 0, 0, c}; return v; }
static inline GV gv_cb(int cb, int off) { GV v = {GV_CB, (uint8_t)cb, (uint16_t)off, 0}; return v; }
static inline bool gv_is_cb(GV v) { return v.k == GV_CB || v.k == GV_CBD; }
static inline bool gv_eq(GV a, GV b) { return a.k == b.k && a.cb == b.cb && a.off == b.off && a.c == b.c; }
static inline GV gv_join(GV a, GV b) {
    if (a.k == GV_TOP) return b;
    if (b.k == GV_TOP) return a;
    if (gv_eq(a, b)) return a;
    if (gv_is_cb(a) && gv_is_cb(b) && a.cb == b.cb && a.off == b.off) { GV r = a; r.k = GV_CBD; r.c = 0; return r; }
    return gv_bot();
}
// a + b (+ carry: x)
static inline GV gv_add(GV a, GV b, bool x) {
    if (a.k == GV_TOP || b.k == GV_TOP) return gv_bot();
    if (gv_is_cb(a) && gv_is_cb(b)) return gv_bot();
    if (gv_is_cb(b)) { GV t = a; a = b; b = t; }
    if (gv_is_cb(a)) {
        if (b.k == GV_CONST && a.k == GV_CB && !x) { a.c += b.c; return a; }
        a.k = GV_CBD; a.c = 0; return a;
    }
    if (a.k == GV_CONST && b.k == GV_CONST && !x) return gv_const(a.c + b.c);
    return gv_bot();
}
static inline GV gv_neg(GV a, bool n) {
    if (!n) return a;
    if (a.k == GV_CONST) return gv_const(-a.c);
    return gv_bot();
}
static inline GV gv_shl(GV a, int s) {
    if (s == 0) return a;
    if (a.k == GV_CONST) return gv_const((int32_t)((uint32_t)a.c << s));
    return gv_bot();
}

// Operand B of the reg / cbuf / imm ALU forms (0x5 / 0x4 / 0x3 classes)
static inline GV gt_opb(const GV *r, uint64_t w) {
    uint64_t top = w >> 60;
    if (top == 5) { int b = (int)gt_bits(w, 20, 8); return b == 255 ? gv_const(0) : r[b]; }
    if (top == 4) return gv_cb((int)gt_bits(w, 34, 5), (int)gt_bits(w, 20, 14) * 4);
    uint32_t v = (uint32_t)gt_bits(w, 20, 19) | ((uint32_t)gt_bits(w, 56, 1) << 19);
    if (v & 0x80000u) v |= 0xFFF00000u;
    return gv_const((int32_t)v);
}
static inline GV gt_reg(const GV *r, int i) { return i == 255 ? gv_const(0) : r[i]; }

static inline bool gt_is_flow(uint64_t w) {
    uint64_t t = w & 0xfff0000000000000ull;
    return t == 0xe240000000000000ull || t == 0xe300000000000000ull || t == 0xe340000000000000ull ||
           t == 0xe350000000000000ull || t == 0xe250000000000000ull || t == 0xe320000000000000ull ||
           t == 0xe260000000000000ull || t == 0xe220000000000000ull || (w & 0xfff8000000000000ull) == 0xf0f8000000000000ull;
}

// The access an instruction makes, -1 none (kind as GtAcc.kind); *a: address register, *wide: 64-bit address
static inline int gt_access(uint64_t w, int *a, bool *wide) {
    *a = (int)gt_bits(w, 8, 8);
    if (GT_M(0xeed0000000000000ull, 0xfff8000000000000ull)) { *wide = gt_bits(w, 45, 1); return 0; }
    if (GT_M(0xeed8000000000000ull, 0xfff8000000000000ull)) { *wide = gt_bits(w, 45, 1); return 1; }
    if (GT_M(0xeef0000000000000ull, 0xfff0000000000000ull)) { *wide = gt_bits(w, 49, 1); return 2; }  // ATOM.CAS
    if (GT_M(0xed00000000000000ull, 0xff00000000000000ull)) { *wide = gt_bits(w, 48, 1); return 2; }  // ATOM
    if (GT_M(0xebf8000000000000ull, 0xfff8000000000000ull)) { *wide = gt_bits(w, 48, 1); return 3; }  // RED
    if (GT_M(0x8000000000000000ull, 0xe000000000000000ull)) { *wide = gt_bits(w, 45, 1); return 4; }  // LD (generic)
    if (GT_M(0xa000000000000000ull, 0xe000000000000000ull)) { *wide = gt_bits(w, 45, 1); return 5; }  // ST (generic)
    return -1;
}

// Registers an instruction writes that the transfer below doesn't model: [d, d + n) and (texture pairs) [d2, d2 + n2)
static inline void gt_kill_set(uint64_t w, int *d, int *n, int *d2, int *n2) {
    *d = (int)gt_bits(w, 0, 8); *n = 1; *d2 = 255; *n2 = 0;
    uint64_t t12 = w & 0xfff0000000000000ull, t13 = w & 0xfff8000000000000ull;
    // no register written: control, stores, predicate writers, barriers
    if ((w >> 56) == 0xe2 || (w >> 56) == 0xe3 || t13 == 0xf0f8000000000000ull || t13 == 0xf0f0000000000000ull ||
        t13 == 0xf0a8000000000000ull || t13 == 0x50b0000000000000ull || t13 == 0xef98000000000000ull ||
        t13 == 0xeed8000000000000ull || GT_M(0xa000000000000000ull, 0xe000000000000000ull) || t13 == 0xef50000000000000ull ||
        t13 == 0xef58000000000000ull || t13 == 0xebf8000000000000ull || t13 == 0xeff0000000000000ull ||
        (w & 0xfff0000000000000ull) == 0xeb20000000000000ull ||
        t12 == 0x5bb0000000000000ull || t12 == 0x4bb0000000000000ull || (w & 0xfef0000000000000ull) == 0x36b0000000000000ull ||
        t12 == 0x5b60000000000000ull || t12 == 0x4b60000000000000ull || (w & 0xfef0000000000000ull) == 0x3660000000000000ull ||
        t13 == 0x5090000000000000ull || t13 == 0x50a0000000000000ull || t12 == 0x5b80000000000000ull ||
        t12 == 0x4b80000000000000ull || (w & 0xfef0000000000000ull) == 0x3680000000000000ull ||
        t13 == 0x5cf0000000000000ull || t13 == 0x4cf0000000000000ull || (w & 0xfef8000000000000ull) == 0x38f0000000000000ull) {
        *n = 0; return;
    }
    int sz = (int)gt_bits(w, 48, 3);
    int nw = sz == 5 ? 2 : sz >= 6 ? 4 : 1;
    if (t13 == 0xeed0000000000000ull || t13 == 0xef40000000000000ull || t13 == 0xef48000000000000ull ||
        GT_M(0x8000000000000000ull, 0xe000000000000000ull)) { *n = nw; return; }
    if (t13 == 0xefd8000000000000ull) { *n = 1 + (int)gt_bits(w, 47, 2); return; }  // ALD
    if (GT_M(0xd000000000000000ull, 0xf600000000000000ull) || GT_M(0xd200000000000000ull, 0xf600000000000000ull)) {
        // TEXS / TLDS: the components (mask by bits 50-52, LAS Recomp translate.c emit_texs) into d0, d0 + 1, d1, d1 + 1;
        // .F16 (bit 59 clear) packs them in pairs into d0 and d1
        int d1 = (int)gt_bits(w, 28, 8), msel = (int)gt_bits(w, 50, 3);
        static const uint8_t m2[] = {1, 2, 4, 8, 3, 9, 10, 12}, m4[] = {7, 11, 13, 14, 15, 15, 15, 15};
        int nc = __builtin_popcount(d1 == 255 ? m2[msel] : m4[msel]);
        if (!gt_bits(w, 59, 1)) { *n = 1; *d2 = nc > 2 ? d1 : 255; *n2 = nc > 2; }
        else { *n = nc < 2 ? nc : 2; *d2 = d1; *n2 = nc > 2 ? nc - 2 : 0; }
        if (*d == 255) *n = 0;
        if (*d2 == 255) *n2 = 0;
        return;
    }
    if (GT_M(0xc038000000000000ull, 0xfc38000000000000ull) || GT_M(0xdeb8000000000000ull, 0xfff8000000000000ull)) {
        *n = __builtin_popcount((unsigned)gt_bits(w, 31, 4)); return;  // TEX: the mask's components from d
    }
    if ((w >> 60) == 0xc || (w >> 60) == 0xd) {  // other texture / surface ops: up to 4 + a second pair
        *n = 4; *d2 = (int)gt_bits(w, 28, 8); *n2 = 2; return;
    }
    if (GT_M(0xed00000000000000ull, 0xff00000000000000ull) || GT_M(0xeef0000000000000ull, 0xfff0000000000000ull)) { *n = 2; return; }
    // doubles: DADD DMUL DFMA DMNMX (any form) write a pair
    uint64_t o = w & 0x0ff8000000000000ull;  // (the opcode without its form nibble)
    if (((w >> 60) >= 3 && (w >> 60) <= 5) && (o == 0x0c70000000000000ull || o == 0x0c80000000000000ull ||
                                              o == 0x0c50000000000000ull || (w & 0x0ff0000000000000ull) == 0x0b70000000000000ull)) { *n = 2; return; }
}

// The register state inside a block: values, plus (predication) each register's last write under a guard when no
// predicate can have changed since (ep): an instruction under the same guard reads that value, a write under the
// opposite guard completes it (both cases covered: the older value is gone). Reset at block starts.
typedef struct { int8_t p; bool n; uint32_t ep; GV v; } GtGuard;
typedef struct { GV r[256]; GtGuard g[256]; uint32_t ep; int gp; bool gn; } GtCtx;

// Instructions known not to write a predicate (everything else ends the guard records)
static inline bool gt_no_pred_write(uint64_t w) {
    uint64_t t13 = w & 0xfff8000000000000ull, t = w >> 60;
    if (t == 0xc || t == 0xd) return true;  // texture fetches (no .P forms here)
    if ((t == 3 || t == 4 || t == 5) && ((w & 0x0ff8000000000000ull) == 0x0c98000000000000ull ||  // MOV
        (w & 0x0ff8000000000000ull) == 0x0c10000000000000ull || (w & 0x0ff0000000000000ull) == 0x0cc0000000000000ull ||  // IADD IADD3
        (w & 0x0ff8000000000000ull) == 0x0c18000000000000ull || (w & 0x0ff8000000000000ull) == 0x0ca0000000000000ull ||  // ISCADD SEL
        (w & 0x0ff8000000000000ull) == 0x0c48000000000000ull || (w & 0x0ff8000000000000ull) == 0x0c28000000000000ull ||  // SHL SHR
        (w & 0x0ff8000000000000ull) == 0x0c58000000000000ull || (w & 0x0ff8000000000000ull) == 0x0c68000000000000ull ||  // FADD FMUL
        (w & 0x0ff8000000000000ull) == 0x0cb0000000000000ull || (w & 0x0ff8000000000000ull) == 0x0cb8000000000000ull ||  // F2I I2F
        (w & 0x0ff8000000000000ull) == 0x0ca8000000000000ull || (w & 0x0ff8000000000000ull) == 0x0ce0000000000000ull ||  // F2F I2I
        (w & 0x0ff8000000000000ull) == 0x0c00000000000000ull || (w & 0x0ff8000000000000ull) == 0x0c38000000000000ull ||  // BFE IMUL
        (w & 0x0ff8000000000000ull) == 0x0c08000000000000ull || (w & 0x0ff8000000000000ull) == 0x0c30000000000000ull ||  // POPC FLO
        (w & 0x0ff8000000000000ull) == 0x0c60000000000000ull || (w & 0x0ff8000000000000ull) == 0x0c20000000000000ull ||  // FMNMX IMNMX
        (w & 0x0ff8000000000000ull) == 0x0c90000000000000ull || (w & 0x0ff0000000000000ull) == 0x0bc0000000000000ull ||  // RRO PRMT
        (w & 0x0ff8000000000000ull) == 0x0bf0000000000000ull)) return true;  // BFI
    if ((w >> 56) == 0x59 || (w >> 56) == 0x49 || (w >> 56) == 0x51 || (w >> 56) == 0x32 || (w >> 56) == 0x33) return true;  // FFMA (+XMAD 0x51)
    if ((w & 0xffc0000000000000ull) == 0x5b00000000000000ull || (w & 0xfe00000000000000ull) == 0x4e00000000000000ull ||
        (w & 0xfec0000000000000ull) == 0x3600000000000000ull) return true;  // XMAD
    if ((w >> 58) == (0x1c >> 2) || (w >> 58) == (0x14 >> 2) || (w >> 52) == 0x010 || (w >> 58) == (0x08 >> 2) ||
        (w >> 56) == 0x1e || (w >> 58) == (0x0c >> 2) || (w >> 56) == 0x1f) return true;  // IADD32I ISCADD32I MOV32I FADD32I FMUL32I FFMA32I IMUL32I
    if (t13 == 0xeed0000000000000ull || t13 == 0xeed8000000000000ull || t13 == 0xef90000000000000ull || t13 == 0xef40000000000000ull ||
        t13 == 0xef50000000000000ull || t13 == 0xef48000000000000ull || t13 == 0xef58000000000000ull || t13 == 0xefd8000000000000ull ||
        t13 == 0xeff0000000000000ull || t13 == 0x5080000000000000ull || t13 == 0xf0c8000000000000ull || t13 == 0xf0f0000000000000ull ||
        t13 == 0x50b0000000000000ull || t13 == 0xef98000000000000ull || (w & 0xff00000000000000ull) == 0xe000000000000000ull)
        return true;  // LDG STG LDC LDL STL LDS STS ALD AST MUFU S2R DEPBAR NOP MEMBAR IPA
    if ((w >> 56) >= 0xe2 && (w >> 56) <= 0xe3) return true;  // flow (ends the block anyway)
    return false;
}

static inline GV gx_get(const GtCtx *x, int i) {
    if (i == 255) return gv_const(0);
    if (x->gp >= 0 && x->g[i].p == x->gp && x->g[i].n == x->gn && x->g[i].ep == x->ep) return x->g[i].v;
    return x->r[i];
}
static inline void gx_set(GtCtx *x, int i, GV v) {
    if (i >= 255) return;
    if (x->gp < 0) { x->r[i] = v; x->g[i].p = -1; return; }
    GtGuard *g = &x->g[i];
    if (g->p == x->gp && g->n != x->gn && g->ep == x->ep) { x->r[i] = gv_join(g->v, v); g->p = -1; return; }  // (complement)
    x->r[i] = gv_join(x->r[i], v);
    g->p = (int8_t)x->gp, g->n = x->gn, g->ep = x->ep, g->v = v;
}
static inline void gx_reset(GtCtx *x) { for (int i = 0; i < 256; i++) x->g[i].p = -1; x->ep = 0; x->gp = -1; }
static inline void gx_guard(GtCtx *x, uint64_t w) {  // (before an instruction: its guard; P7 = always)
    int pr = (int)gt_bits(w, 16, 3); bool prn = gt_bits(w, 19, 1);
    uint64_t t12 = w & 0xfff0000000000000ull;
    if (t12 == 0xe290000000000000ull || t12 == 0xe2a0000000000000ull || t12 == 0xe2b0000000000000ull) pr = 7, prn = false;
    x->gp = pr == 7 ? -1 : pr; x->gn = prn;
}
// One instruction's effect on the register state
static inline void gt_step(GtCtx *x, uint64_t w) {
    int d = (int)gt_bits(w, 0, 8), a = (int)gt_bits(w, 8, 8);
    int pr = (int)gt_bits(w, 16, 3); bool prn = gt_bits(w, 19, 1);
    uint64_t t12 = w & 0xfff0000000000000ull;
    if (t12 == 0xe290000000000000ull || t12 == 0xe2a0000000000000ull || t12 == 0xe2b0000000000000ull) return;
    if (pr == 7 && prn) return;  // never runs
    gx_guard(x, w);
    GV r[256];  // (the operands as this instruction's guard sees them: only the ones read)
    r[a] = gx_get(x, a);
    { int b = (int)gt_bits(w, 20, 8), cc = (int)gt_bits(w, 39, 8); r[b] = gx_get(x, b); r[cc] = gx_get(x, cc); }
    GV res[4]; int nres = 0, dst = d;
    bool known = true;
    if (GT_M(0x5c98000000000000ull, 0xfff8000000000000ull) || GT_M(0x4c98000000000000ull, 0xfff8000000000000ull) ||
        GT_M(0x3898000000000000ull, 0xfef8000000000000ull)) {  // MOV
        res[0] = gt_opb(r, w); nres = 1;
    } else if (GT_M(0x0100000000000000ull, 0xfff0000000000000ull)) {  // MOV32I
        res[0] = gv_const((int32_t)gt_bits(w, 20, 32)); nres = 1;
    } else if (GT_M(0x5c10000000000000ull, 0xfff8000000000000ull) || GT_M(0x4c10000000000000ull, 0xfff8000000000000ull) ||
               GT_M(0x3810000000000000ull, 0xfef8000000000000ull)) {  // IADD (neg a 49, neg b 48, X 43)
        res[0] = gv_add(gv_neg(gt_reg(r, a), gt_bits(w, 49, 1)), gv_neg(gt_opb(r, w), gt_bits(w, 48, 1)), gt_bits(w, 43, 1)); nres = 1;
    } else if (GT_M(0x1c00000000000000ull, 0xfe00000000000000ull)) {  // IADD32I (neg a 56, X 53)
        res[0] = gv_add(gv_neg(gt_reg(r, a), gt_bits(w, 56, 1)), gv_const((int32_t)gt_bits(w, 20, 32)), gt_bits(w, 53, 1)); nres = 1;
    } else if (GT_M(0x5cc0000000000000ull, 0xfff0000000000000ull) || GT_M(0x4cc0000000000000ull, 0xfff0000000000000ull) ||
               GT_M(0x38c0000000000000ull, 0xfef0000000000000ull)) {  // IADD3 (neg 51 / 50 / 49, X 48; reg form shifts 37-38)
        if ((w >> 60) == 5 && gt_bits(w, 37, 2)) res[0] = gv_bot();
        else {
            GV s = gv_add(gv_neg(gt_reg(r, a), gt_bits(w, 51, 1)), gv_neg(gt_opb(r, w), gt_bits(w, 50, 1)), false);
            res[0] = gv_add(s, gv_neg(gt_reg(r, (int)gt_bits(w, 39, 8)), gt_bits(w, 49, 1)), gt_bits(w, 48, 1));
        }
        nres = 1;
    } else if (GT_M(0x5c18000000000000ull, 0xfff8000000000000ull) || GT_M(0x4c18000000000000ull, 0xfff8000000000000ull) ||
               GT_M(0x3818000000000000ull, 0xfef8000000000000ull)) {  // ISCADD (a << s) + b
        res[0] = gv_add(gv_shl(gv_neg(gt_reg(r, a), gt_bits(w, 49, 1)), (int)gt_bits(w, 39, 5)), gv_neg(gt_opb(r, w), gt_bits(w, 48, 1)), false);
        nres = 1;
    } else if (GT_M(0x1400000000000000ull, 0xfc00000000000000ull)) {  // ISCADD32I
        res[0] = gv_add(gv_shl(gt_reg(r, a), (int)gt_bits(w, 53, 5)), gv_const((int32_t)gt_bits(w, 20, 32)), false); nres = 1;
    } else if (GT_M(0x5bd0000000000000ull, 0xfff8000000000000ull) || GT_M(0x4bd0000000000000ull, 0xfff8000000000000ull) ||
               GT_M(0x36d0000000000000ull, 0xfef8000000000000ull)) {  // LEA (a << s) + b, s bits 39-43, neg a 45, X 46
        res[0] = gv_add(gv_shl(gv_neg(gt_reg(r, a), gt_bits(w, 45, 1)), (int)gt_bits(w, 39, 5)), gt_opb(r, w), gt_bits(w, 46, 1)); nres = 1;
    } else if (GT_M(0x5bd8000000000000ull, 0xfff8000000000000ull) || GT_M(0x1800000000000000ull, 0xfc00000000000000ull)) {  // LEA.HI
        GV b = (w >> 60) == 5 ? gt_reg(r, (int)gt_bits(w, 20, 8)) : gv_cb((int)gt_bits(w, 34, 5), (int)gt_bits(w, 20, 14) * 4);
        res[0] = gv_is_cb(b) ? (GV){GV_CBD, b.cb, b.off, 0} : gv_bot(); nres = 1;
    } else if (GT_M(0x5ca0000000000000ull, 0xfff8000000000000ull) || GT_M(0x4ca0000000000000ull, 0xfff8000000000000ull) ||
               GT_M(0x38a0000000000000ull, 0xfef8000000000000ull)) {  // SEL
        res[0] = gv_join(gt_reg(r, a), gt_opb(r, w)); nres = 1;
    } else if (GT_M(0x5b00000000000000ull, 0xffc0000000000000ull) || GT_M(0x4e00000000000000ull, 0xfe00000000000000ull) ||
               GT_M(0x3600000000000000ull, 0xfec0000000000000ull) || GT_M(0x5100000000000000ull, 0xff80000000000000ull)) {  // XMAD
        // d = a * b + c: a base in c with a plain mode keeps its word (offset unknown)
        GV cv = (w >> 56) == 0x51 ? gv_cb((int)gt_bits(w, 34, 5), (int)gt_bits(w, 20, 14) * 4) : gt_reg(r, (int)gt_bits(w, 39, 8));
        int mode = (w >> 56) == 0x5b || (w >> 56) == 0x36 || (w >> 56) == 0x37 ? (int)gt_bits(w, 50, 3) : (int)gt_bits(w, 50, 2);
        bool psl_mrg = ((w >> 56) == 0x5b || (w >> 56) == 0x36 || (w >> 56) == 0x37) && gt_bits(w, 36, 2);
        res[0] = gv_is_cb(cv) && mode == 0 && !psl_mrg ? (GV){GV_CBD, cv.cb, cv.off, 0} : gv_bot(); nres = 1;
    } else if (GT_M(0x5c48000000000000ull, 0xfff8000000000000ull) || GT_M(0x4c48000000000000ull, 0xfff8000000000000ull) ||
               GT_M(0x3848000000000000ull, 0xfef8000000000000ull)) {  // SHL
        GV b = gt_opb(r, w), av = gt_reg(r, a);
        res[0] = b.k == GV_CONST && av.k == GV_CONST ? gv_const((int32_t)((uint32_t)av.c << (b.c & 31))) : gv_bot(); nres = 1;
    } else if (GT_M(0xef90000000000000ull, 0xfff8000000000000ull)) {  // LDC c[idx][reg + imm]
        int idx = (int)gt_bits(w, 36, 5), sz = (int)gt_bits(w, 48, 3);
        int64_t off = (int64_t)(int16_t)gt_bits(w, 20, 16);  // signed, as in the LDC emitter
        GV av = gt_reg(r, a);
        int n = sz == 5 ? 2 : 1;
        for (int i = 0; i < n; i++)
            res[i] = av.k == GV_CONST ? gv_cb(idx, (int)(off + av.c + 4 * i)) : gv_bot();
        nres = n;
    } else known = false;
    if (!known) {
        int kd, kn, kd2, kn2;
        gt_kill_set(w, &kd, &kn, &kd2, &kn2);
        for (int i = 0; i < kn; i++) if (kd + i < 255) x->r[kd + i] = gv_bot(), x->g[kd + i].p = -1;
        for (int i = 0; i < kn2; i++) if (kd2 + i < 255) x->r[kd2 + i] = gv_bot(), x->g[kd2 + i].p = -1;
    } else for (int i = 0; i < nres; i++) gx_set(x, dst + i, res[i]);
    if (!gt_no_pred_write(w)) x->ep++;
}

// Does this instruction read c0[off] with off in the stage's window at +8 (the size)? (statically addressed forms)
static inline bool gt_reads_size(uint64_t w, uint32_t base) {
    int cb = -1, off = 0;
    if ((w >> 60) == 4 || (w >> 56) == 0x51 || (w >> 56) == 0x53) cb = (int)gt_bits(w, 34, 5), off = (int)gt_bits(w, 20, 14) * 4;
    else if (GT_M(0xef90000000000000ull, 0xfff8000000000000ull) && gt_bits(w, 8, 8) == 255) cb = (int)gt_bits(w, 36, 5), off = (int)gt_bits(w, 20, 16);
    return cb == 0 && off >= (int)base && off < (int)base + 256 && (off & 15) == 8;
}

// A BRX's jump table (LAS Recomp translate.c brx_table_labels' rule): ra set by an LDC from c1 a few instructions before,
// nothing else writing it; the table's entries (relative to the BRX) in the shader's constants. Targets into t[], count.
static int gt_brx_targets(const uint64_t *code, size_t i, size_t end, const uint8_t *cdata, size_t clen, uint32_t *t) {
    if (!cdata) return -1;
    uint64_t brx = code[i];
    int ra = (int)gt_bits(brx, 8, 8);
    int64_t imm = gt_sbits(brx, 20, 24), table = -1;
    if (ra == 255) return -1;
    for (size_t k = i, seen = 0; k-- > 0 && seen < 256;) {
        if (k % 4 == 0) continue;
        seen++;
        uint64_t w = code[k];
        if ((w & 0xfff0000000000000ull) >= 0xe200000000000000ull && (w & 0xfff0000000000000ull) <= 0xe350000000000000ull) return -1;
        if ((w & 0xfff8000000000000ull) == 0xef90000000000000ull && (int)gt_bits(w, 0, 8) == ra) {
            if (gt_bits(w, 36, 5) != 1 || gt_bits(w, 48, 3) != 4) return -1;
            table = (int64_t)gt_bits(w, 20, 16);
            break;
        }
        if ((int)gt_bits(w, 0, 8) == ra) return -1;
    }
    if (table < 0) return -1;
    int n = 0;
    for (int k = 0; k < 256 && (size_t)table + 4 * k + 4 <= clen; k++) {
        int32_t v; memcpy(&v, cdata + table + 4 * k, 4);
        int64_t x = (int64_t)i * 8 + 8 + v + imm;
        if (x < 8 || (x & 7) || (size_t)(x / 8) >= end) break;
        if (((x / 8) % 4) == 0) x += 8;
        if ((size_t)(x / 8) >= end) break;
        t[n++] = (uint32_t)(x / 8);
    }
    return n > 0 ? n : -1;
}

// SYNC / BRK / CONT targets resolved statically (as LAS Recomp translate.c static_stacks_resolve: each label's SSY / PBK / PCNT
// stack contents must agree on every path), BRX with known tables followed. pop[i]: the target word of the pop at i.
typedef struct { uint8_t n[3]; uint32_t v[3][16]; } GtStk;
static bool gt_stacks(const uint64_t *code, size_t end, const uint8_t *label, const int *brxn, const uint32_t *brxt, uint32_t *pop) {
    GtStk *at = calloc(end + 1, sizeof *at);
    uint8_t *seen = calloc(end + 1, 1);
    size_t *work = malloc((end + 1) * sizeof *work), nwork = 0;
    bool ok = true;
#define GT_ENQ(idx, st) do { size_t e_ = (idx); \
        if (e_ >= end || !label[e_]) { ok = false; break; } \
        if (seen[e_]) { if (memcmp(&at[e_], (st), sizeof(GtStk))) ok = false; break; } \
        seen[e_] = 1; at[e_] = *(st); work[nwork++] = e_; } while (0)
    GtStk s0; memset(&s0, 0, sizeof s0);
    GT_ENQ(1, &s0);
    while (ok && nwork) {
        size_t i = work[--nwork];
        GtStk s = at[i];
        for (bool first = true; ok; first = false, i++) {
            if (i % 4 == 0) continue;
            if (i >= end) break;
            if (!first && label[i]) { GT_ENQ(i, &s); break; }
            uint64_t w = code[i], t12 = w & 0xfff0000000000000ull;
            int pr = (int)gt_bits(w, 16, 3); bool prn = gt_bits(w, 19, 1);
            int64_t tt = (int64_t)i * 8 + 8 + gt_sbits(w, 20, 24);
            if (tt >= 0 && ((tt / 8) % 4) == 0) tt += 8;
            int k = t12 == 0xe290000000000000ull ? 0 : t12 == 0xe2a0000000000000ull ? 1 : t12 == 0xe2b0000000000000ull ? 2 : -1;
            if (k >= 0) {
                if ((w & 0x20) || s.n[k] >= 16 || tt < 0) { ok = false; break; }
                s.v[k][s.n[k]++] = (uint32_t)(tt / 8);
                continue;
            }
            if (pr == 7 && prn) continue;
            bool guarded = !(pr == 7 && !prn);
            if (t12 == 0xe250000000000000ull && brxn[i]) {
                for (int j = 0; j < brxn[i] && ok; j++) GT_ENQ(brxt[i * 256 + j], &s);
                if (!guarded) break;
                continue;
            }
            if (t12 == 0xe200000000000000ull || t12 == 0xe210000000000000ull || t12 == 0xe250000000000000ull ||
                t12 == 0xe260000000000000ull || t12 == 0xe270000000000000ull || t12 == 0xe280000000000000ull ||
                t12 == 0xe310000000000000ull || t12 == 0xe320000000000000ull || t12 == 0xe220000000000000ull) { ok = false; break; }
            if ((w & 0xfff0000000000020ull) == 0xe240000000000000ull) {
                if (tt < 0) { ok = false; break; }
                GT_ENQ((size_t)(tt / 8), &s);
                if (!guarded && gt_bits(w, 0, 5) == 0xF) break;
                continue;
            }
            if (t12 == 0xe300000000000000ull) { if (!guarded) break; continue; }
            int pk = (w & 0xfff8000000000000ull) == 0xf0f8000000000000ull ? 0 : t12 == 0xe340000000000000ull ? 1 :
                     t12 == 0xe350000000000000ull ? 2 : -1;
            if (pk >= 0) {
                if (!s.n[pk]) { ok = false; break; }
                uint32_t tgt = s.v[pk][s.n[pk] - 1];
                if (pop[i] && pop[i] != tgt) { ok = false; break; }
                pop[i] = tgt;
                GtStk t = s;
                if (pk != 2) t.v[pk][--t.n[pk]] = 0;
                GT_ENQ(tgt, &t);
                if (!guarded) break;
                continue;
            }
        }
    }
#undef GT_ENQ
    free(at); free(seen); free(work);
    return ok;
}

// code: the first instruction group (scheduling word at index 0); end: words. base: the stage's descriptor window;
// cdata / clen: the shader's constants (c1: BRX jump tables), NULL if unknown
static GtResult gt_analyze(const uint64_t *code, size_t end, uint32_t base, const uint8_t *cdata, size_t clen) {
    GtResult R = {0};
    uint8_t *lead = calloc(end + 2, 1);
    bool any_brx = false;
    int nssy = 0, npbk = 0, npcnt = 0;
    uint32_t *ssy = calloc(end + 1, 4), *pbk = calloc(end + 1, 4), *pcnt = calloc(end + 1, 4);
    if (end > 1) lead[1] = 1;
    uint32_t *brxt = NULL; int *brxn = calloc(end + 1, sizeof(int));  // (per BRX: its table's targets at brxt + i * 256)
    for (size_t i = 0; i < end; i++) {
        if (i % 4 == 0) continue;
        uint64_t w = code[i];
        uint64_t t12 = w & 0xfff0000000000000ull;
        int64_t t = (int64_t)i * 8 + 8 + gt_sbits(w, 20, 24);
        if (t >= 0 && ((t / 8) % 4) == 0) t += 8;
        bool rel = t12 == 0xe240000000000000ull || t12 == 0xe290000000000000ull || t12 == 0xe2a0000000000000ull ||
                   t12 == 0xe2b0000000000000ull || t12 == 0xe260000000000000ull;
        if (rel && !(w & 0x20) && t >= 0 && (size_t)(t / 8) < end) {
            lead[t / 8] = 1;
            if (t12 == 0xe290000000000000ull) ssy[nssy++] = (uint32_t)(t / 8);
            if (t12 == 0xe2a0000000000000ull) pbk[npbk++] = (uint32_t)(t / 8);
            if (t12 == 0xe2b0000000000000ull) pcnt[npcnt++] = (uint32_t)(t / 8);
        }
        if (t12 == 0xe250000000000000ull) {
            uint32_t tt[256];
            int nt = gt_brx_targets(code, i, end, cdata, clen, tt);
            if (nt < 0) any_brx = true;
            else {
                brxn[i] = nt;
                brxt = realloc(brxt, (i + 1) * 256 * 4);  // (sparse: sized to the last BRX)
                memcpy(brxt + i * 256, tt, (size_t)nt * 4);
                for (int k = 0; k < nt; k++) lead[tt[k]] = 1;
                R.brx_tab++;
            }
        }
        if (t12 == 0xe220000000000000ull || t12 == 0xe320000000000000ull) any_brx = true;
        if (gt_is_flow(w) || t12 == 0xe260000000000000ull) { size_t n = i + 1; if (n % 4 == 0) n++; if (n < end) lead[n] = 1; }
        if (gt_reads_size(w, base)) R.size_read = true;
    }
    R.brx = any_brx;
    if (any_brx) for (size_t i = 0; i < end; i++) if (i % 4) lead[i] = 1;
    uint32_t *pop = calloc(end + 1, 4);
    if (!brxt) brxt = calloc(1, 4);
    R.stacks = !any_brx && gt_stacks(code, end, lead, brxn, brxt, pop);
    // blocks
    int *blk_of = calloc(end + 1, sizeof(int)), nb = 0;
    uint32_t *bfirst = calloc(end + 1, 4);
    for (size_t i = 0; i < end; i++) {
        if (i % 4 == 0) { blk_of[i] = nb - 1; continue; }
        if (lead[i] || nb == 0) bfirst[nb++] = (uint32_t)i;
        blk_of[i] = nb - 1;
    }
    R.nblocks = nb;
    uint32_t *blast = calloc(nb + 1, 4);
    for (int b = 0; b < nb; b++) {
        size_t e = b + 1 < nb ? bfirst[b + 1] : end;
        size_t l = e - 1; while (l % 4 == 0) l--;
        blast[b] = (uint32_t)l;
    }
    GV *in = malloc((size_t)nb * 256 * sizeof(GV));
    for (size_t i = 0; i < (size_t)nb * 256; i++) in[i] = (GV){GV_TOP, 0, 0, 0};
    if (nb) for (int k = 0; k < 256; k++) in[k] = gv_bot();
    uint8_t *inq = calloc(nb + 1, 1);
    int *q = malloc(sizeof(int) * (nb + 1)), qh = 0, qt = 0;
    if (nb) { q[qt++] = 0; inq[0] = 1; }
    GtCtx *X = malloc(sizeof *X);
    GV *st = X->r;
    int *succ = malloc(sizeof(int) * (size_t)(nb + 4 + end + 256));
    while (qh != qt) {
        int b = q[qh]; qh = (qh + 1) % (nb + 1); inq[b] = 0;
        memcpy(st, in + (size_t)b * 256, 256 * sizeof(GV)); gx_reset(X);
        for (size_t i = bfirst[b]; i <= blast[b]; i++) { if (i % 4) gt_step(X, code[i]); }
        uint64_t w = code[blast[b]];
        uint64_t t12 = w & 0xfff0000000000000ull;
        int pr = (int)gt_bits(w, 16, 3); bool prn = gt_bits(w, 19, 1);
        bool uncond = pr == 7 && !prn;
        int ns = 0;
        bool fall = true;
        int64_t t = (int64_t)blast[b] * 8 + 8 + gt_sbits(w, 20, 24);
        if (t >= 0 && ((t / 8) % 4) == 0) t += 8;
        if (t12 == 0xe240000000000000ull || t12 == 0xe260000000000000ull) {
            if (t >= 0 && (size_t)(t / 8) < end && !(w & 0x20)) succ[ns++] = blk_of[t / 8];
            if (t12 == 0xe240000000000000ull && uncond && gt_bits(w, 0, 5) == 0xF) fall = false;
        } else if (t12 == 0xe300000000000000ull) fall = !uncond;
        else if (R.stacks && ((w & 0xfff8000000000000ull) == 0xf0f8000000000000ull || t12 == 0xe340000000000000ull ||
                              t12 == 0xe350000000000000ull)) {
            if (pop[blast[b]]) succ[ns++] = blk_of[pop[blast[b]]];  // (0: the pop never runs - unreached)
            fall = !uncond;
        } else if ((w & 0xfff8000000000000ull) == 0xf0f8000000000000ull) { for (int k = 0; k < nssy; k++) succ[ns++] = blk_of[ssy[k]]; fall = !uncond; }
        else if (t12 == 0xe340000000000000ull) { for (int k = 0; k < npbk; k++) succ[ns++] = blk_of[pbk[k]]; fall = !uncond; }
        else if (t12 == 0xe350000000000000ull) { for (int k = 0; k < npcnt; k++) succ[ns++] = blk_of[pcnt[k]]; fall = !uncond; }
        else if (t12 == 0xe250000000000000ull && brxn[blast[b]]) {
            for (int k = 0; k < brxn[blast[b]]; k++) succ[ns++] = blk_of[brxt[blast[b] * 256 + k]];
            fall = !uncond;
        } else if (t12 == 0xe250000000000000ull || t12 == 0xe220000000000000ull || t12 == 0xe320000000000000ull) {
            for (int k = 0; k < nb; k++) succ[ns++] = k;
        }
        if (fall && b + 1 < nb) succ[ns++] = b + 1;
        for (int j = 0; j < ns; j++) {
            int s = succ[j];
            GV *si = in + (size_t)s * 256;
            bool ch = false;
            for (int k = 0; k < 255; k++) { GV n = gv_join(si[k], st[k]); if (!gv_eq(n, si[k])) { si[k] = n; ch = true; } }
            if (ch && !inq[s]) { inq[s] = 1; q[qt] = s; qt = (qt + 1) % (nb + 1); }
        }
    }
    // classify
    int cap = 64;
    R.acc = malloc(sizeof(GtAcc) * cap);
    for (int b = 0; b < nb; b++) {
        if (in[(size_t)b * 256].k == GV_TOP && b) continue;  // unreachable
        memcpy(st, in + (size_t)b * 256, 256 * sizeof(GV)); gx_reset(X);
        for (size_t i = bfirst[b]; i <= blast[b]; i++) {
            if (i % 4 == 0) continue;
            uint64_t w = code[i];
            int ar; bool wide;
            int kind = gt_access(w, &ar, &wide);
            if (kind >= 0 && !(gt_bits(w, 16, 3) == 7 && gt_bits(w, 19, 1))) {
                GtAcc x = {(uint32_t)i * 8, (uint8_t)kind, GT_C, -1, false, 0, 0, 0};
                gx_guard(X, w);
                GV lo = gx_get(X, ar), hi = wide ? gx_get(X, ar + 1) : gv_const(0);
                if (gv_is_cb(lo)) {
                    bool win = lo.cb == 0 && lo.off >= base && lo.off < base + 256 && (lo.off & 15) == 0;
                    if (win) {
                        bool himatch = !wide || (gv_is_cb(hi) && hi.cb == 0 && hi.off == lo.off + 4);
                        x.cls = himatch ? GT_A : GT_A_LO;
                        x.slot = (int8_t)((lo.off - base) >> 4);
                        x.dyn = lo.k == GV_CBD;
                        x.off_c = lo.c;
                    } else if (base == 0x310 && lo.cb == 0 && lo.off >= 0x210 && lo.off < 0x310 && (lo.off & 15) == 0) {
                        x.cls = GT_AU, x.slot = (int8_t)(16 + ((lo.off - 0x210) >> 4)), x.dyn = lo.k == GV_CBD, x.off_c = lo.c;
                        if (wide && !(gv_is_cb(hi) && hi.cb == 0 && hi.off == lo.off + 4)) x.cls = GT_A_LO;
                    } else x.cls = GT_B, x.cb = lo.cb, x.cboff = lo.off;
                }
                if (R.nacc == cap) R.acc = realloc(R.acc, sizeof(GtAcc) * (cap *= 2));
                R.acc[R.nacc++] = x;
            }
            gt_step(X, w);
        }
    }
    free(pop); free(X); free(brxt); free(brxn); free(lead); free(ssy); free(pbk); free(pcnt); free(blk_of); free(bfirst); free(blast); free(in); free(inq); free(q); free(succ);
    return R;
}

// The plan for one vertex / fragment program (maxwell_gmem_ssbo): which LDG reads which storage slot (c->gss_slot), and
// whether every global access is such a load (c->gss_only: then, with the copies' table, the shader takes no heap).
static void gss_plan(Ctx *c, const uint8_t *code, size_t end, const uint8_t *cdata, size_t clen) {
    uint64_t *cw = malloc((end + 1) * 8);  // (aligned)
    memcpy(cw, code, end * 8);
    GtResult r = gt_analyze(cw, end, c->stage == STAGE_FRAGMENT ? 0x510u : 0x110u, cdata, clen);
    free(cw);
    if (r.nacc) {
        c->gss_slot = malloc(end + 1);
        memset(c->gss_slot, -1, end + 1);
        bool all = true;
        for (int i = 0; i < r.nacc; i++) {
            const GtAcc *x = &r.acc[i];
            if (x->kind == 0 && x->cls == GT_A && x->slot >= 0 && x->slot < 16) c->gss_slot[x->pc / 8] = x->slot;
            else all = false;
        }
        c->gss_only = all && maxwell_gmem_mirror;
    }
    free(r.acc);
}

// GLSL: the size of the local memory array (words: a power of two, at most LMEM_WORDS; the accesses wrap at it as
// they did at LMEM_WORDS). The array is the shader's stack on drivers that keep it in memory, and stack is costly
// there: PanVK gives each command buffer that uses a shader with a stack over 512 B its own buffer of stack x threads
// x cores (38 MB on an RK3588 for the fixed 1 KB). The size covers every immediate address (RZ + offset). A
// register-indexed access is bounded by the SPH's local memory size (low + high: the guest compiler's own per-thread
// need) in graphics stages; compute (no SPH here) and a size of 0 keep LMEM_WORDS, as does a negative immediate.
// (GLSL compute) the shared memory array's size in words: a power of two (the accesses wrap at it, as local memory's
// do) covering the program's own shared size (maxwell_cs_shared_bytes: the control section's, exec.c) and every
// immediate address (RZ + offset) of LDS / STS / ATOMS. Without the control section (a prepared shader record) a
// register-indexed access takes maxwell_cs_shared_max, the device's limit. 0: no shared memory access; -1: over the
// device's limit.
static int smem_size(const uint64_t *code, size_t end) {
    uint64_t need = 0;
    bool any = false, indexed = false;
    for (size_t i = 0; i < end; i++) {
        if (i % 4 == 0) continue;
        uint64_t w = code[i], t13 = w & 0xfff8000000000000ull;
        int64_t lo, hi;
        if (t13 == 0xef48000000000000ull || t13 == 0xef58000000000000ull) {  // LDS / STS: Ra + imm24 bytes
            int sz = (int)bits(w, 48, 3);
            lo = sbits(w, 20, 24), hi = lo + (sz == 5 ? 8 : sz >= 6 ? 16 : 4);
        } else if ((w & 0xff00000000000000ull) == 0xec00000000000000ull) {  // ATOMS: (Ra >> 2) + imm22 words
            lo = sbits(w, 30, 22) * 4, hi = lo + 4;
        } else continue;
        any = true;
        if (bits(w, 8, 8) != RZ || lo < 0) indexed = true;
        else if ((uint64_t)hi > need) need = (uint64_t)hi;
    }
    if (!any) return 0;
    uint64_t bytes = maxwell_cs_shared_bytes ? maxwell_cs_shared_bytes : indexed ? maxwell_cs_shared_max : 0;
    if (need > bytes) bytes = need;
    uint64_t cap = 4;
    while (cap * 2 <= maxwell_cs_shared_max) cap *= 2;  // (the limit, rounded down to a power of two)
    uint64_t sz = 4;
    while (sz < bytes) sz *= 2;
    if (sz > cap) return -1;  // (a limit that is no power of two: its power of two below, so the wrap stays exact)
    return (int)(sz / 4);
}

static int lmem_size(const uint64_t *code, size_t end, const uint8_t *sph) {
    uint64_t need = 0;
    bool indexed = false;
    for (size_t i = 0; i < end; i++) {
        if (i % 4 == 0) continue;
        uint64_t w = code[i];
        if ((w & 0xfff8000000000000ull) != 0xef40000000000000ull && (w & 0xfff8000000000000ull) != 0xef50000000000000ull) continue;
        int size = (int)bits(w, 48, 3);
        int64_t off = sbits(w, 20, 24);
        if ((int)bits(w, 8, 8) != RZ) { indexed = true; continue; }
        if (off < 0) return LMEM_WORDS;  // (wraps to a high address)
        uint64_t e = (uint64_t)off + (size == 5 ? 8 : size >= 6 ? 16 : 4);
        if (e > need) need = e;
    }
    if (indexed) {
        uint32_t lo = 0, hi = 0;
        if (sph) { memcpy(&lo, sph + 4, 4); memcpy(&hi, sph + 8, 4); }
        uint64_t declared = (uint64_t)(lo & 0xFFFFFFu) + (hi & 0xFFFFFFu);  // (low + high local memory size, bytes)
        if (!declared) return LMEM_WORDS;
        if (declared > need) need = declared;
    }
    int words = 1;
    while (words < LMEM_WORDS && (uint64_t)words * 4 < need) words *= 2;
    return words;
}

// One instruction; a bindless lookup whose handle comes from several constant sources (bindless_slot: bl_nsel) again
// once per source, in an if / else chain on hsel<h>. After a handle load of the plan: hsel<h> = its source.
static void emit_insn(Ctx *c, uint64_t w, uint32_t pc) {
    size_t at = c->body.len;
    c->bl_nsel = 0, c->bl_force = -1;
    emit_insn_one(c, w, pc);
    if (c->bl_nsel > 1 && !c->fail) {
        int n = c->bl_nsel, h = c->bl_sel_h;
        c->body.len = at;
        if (c->body.buf) c->body.buf[at] = 0;
        c->hsel_used[h] = 1;
        for (int k = 0; k < n && !c->fail; k++) {
            uint32_t v = (uint32_t)c->bl_sel[k].cb << 16 | c->bl_sel[k].off;
            if (!k) sp(&c->body, "    if (hsel%d == %uu) {\n", h, v);
            else if (k < n - 1) sp(&c->body, "    } else if (hsel%d == %uu) {\n", h, v);
            else sp(&c->body, "    } else {  // hsel%d == %uu\n", h, v);
            c->bl_force = k;
            emit_insn_one(c, w, pc);
        }
        sp(&c->body, "    }\n");
    }
    c->bl_nsel = 0, c->bl_force = -1;
    HselPlan *pl = c->hplan;
    for (int q = 0; pl && pl->ready && q < pl->n; q++)
        if (pl->w[q].j == pc / 8) {
            int pr = (int)bits(w, 16, 3);
            char pb[16];
            if (pr == PT) sp(&c->body, "    hsel%d = %uu;\n", pl->w[q].h, pl->w[q].v);
            else sp(&c->body, "    if (%s) hsel%d = %uu;\n", pred(c, pr, bits(w, 19, 1), pb), pl->w[q].h, pl->w[q].v);
            c->hsel_used[pl->w[q].h] = 1;
        }
}

static ShaderInfo *translate_pass(const uint8_t *blob, size_t max_size, int stage, const ShaderKey *key, HselPlan *plan);
// Two passes when a lookup needs a select: the first finds its handle loads (HselPlan), the second sets hsel<h> there
ShaderInfo *maxwell_translate(const uint8_t *blob, size_t max_size, int stage, const ShaderKey *key) {
    HselPlan plan = {0};
    ShaderInfo *info = translate_pass(blob, max_size, stage, key, &plan);
    if (plan.n && info && info->msl) {
        maxwell_free(info);
        plan.ready = true;
        info = translate_pass(blob, max_size, stage, key, &plan);
    }
    free(plan.w);
    return info;
}

static ShaderInfo *translate_pass(const uint8_t *blob, size_t max_size, int stage, const ShaderKey *key, HselPlan *hplan) {
    ShaderInfo *info = calloc(1, sizeof *info);
    info->stage = stage;
    Ctx *c = calloc(1, sizeof *c);
    c->info = info;
    c->key = key;
    c->stage = stage;
    c->ipa_mode = -1;
    c->bl_force = -1;
    c->hplan = hplan;
    c->glsl = key && key->glsl;
    const uint8_t *sph = blob + 0x30;
    const uint8_t *code = blob + 0x80;
    // compute programs have neither the 0x30-byte NVN header nor an SPH. Older GLSLC (an early title): no header
    // either, code starts at the blob. Newer GLSLC (later titles): a 0x100-byte header that
    // starts with the magic 0x12345679 (graphics: 0x12345678), then the code. The blob (code_addr) stays the base of
    // the constants (const_offset) and of the content hash; only the instructions start later.
    if (stage == STAGE_COMPUTE)
        code = max_size > 0x100 && *(const uint32_t *)blob == 0x12345679u ? blob + 0x100 : blob;
    if (stage == STAGE_FRAGMENT) {
        c->omap_target = *(const uint32_t *)(sph + 0x48);
        c->omap_depth = (*(const uint32_t *)(sph + 0x4C) >> 1) & 1;
        // MRT enable (SPH word 0 bit 14) clear: the hardware broadcasts colour 0 to every bound colour target, the
        // GL gl_FragColor behaviour (Mesa's nvc0 sets the bit for every shader that doesn't write gl_FragColor; NAK
        // calls it a "should color0 be broadcast to all render targets?" bit). Such a program has only target 0 in
        // its output map, so targets 1-7 get target 0's registers here too and out_mask names them: the renderer
        // then writes every bound target instead of masking the ones the shader seemed not to write. 21,991 fragment
        // programs in 18 first-party games are like that (the largest five: 9047, 7248, 3049, 1916, 682;
        // two others 1 and 0).
        // NXGLUE_DEBUG_FEATURE=mrt_broadcast=0: target 0 alone, as before.
        static int mrtb = -1;
        if (mrtb < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:mrt_broadcast"); mrtb = !e || atoi(e) != 0; }
        uint32_t m0 = c->omap_target & 0xFu;
        if (mrtb && (sph[0] & 0x1F) == 2 && !((sph[1] >> 6) & 1) && m0)
            for (int rt = 1; rt < 8; rt++) c->omap_bcast |= m0 << (4 * rt);
        // The SPH's generic input map (from 0x18, a byte per attribute, 2 bits per component: 0 unused, 1 constant,
        // 2 perspective, 3 screen linear). A screen-linear attribute is interpolated without perspective (GLSL
        // noperspective, MSL center_no_perspective), and IPA pass reads it as it is: the hardware has no 1/w in it.
        // Read as perspective, IPA pass of it came out divided by w - e.g. One game's water (727b51d200) writes
        // its screen position (clip xy / w) there for the refraction lookup, which then sat at the screen centre
        // for the whole water surface: pale, milky water on some frames. The guest compilers never mix screen-linear
        // and perspective components in one attribute (none in the shader corpora); a mixed one stays perspective.
        // NXGLUE_DEBUG_FEATURE=screen_linear=0: every input as perspective, as before.
        static int lin = -1;
        if (lin < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:screen_linear"); lin = !e || atoi(e) != 0; }
        bool pixel_sph = (sph[0] & 0x1F) == 2;  // (not a pixel SPH: no input map to read)
        for (int a = 0; lin && pixel_sph && a < 32; a++) {
            uint8_t m = sph[0x18 + a];
            bool any_lin = false, any_persp = false;
            for (int k = 0; k < 4; k++) { int t = (m >> (2 * k)) & 3; any_lin |= t == 3; any_persp |= t == 2; }
            if (any_lin && !any_persp) c->noperspective_mask |= 1u << a;
        }
    }
    // find the end: the last EXIT followed by self-branch padding, or max_size
    size_t n = (max_size - (code - blob)) / 8;
    // (at most 0x40000 words, 2 MiB: one game has fragment programs of ~49,700 instructions, past 512 KiB, which a
    // cap of 65,536 words cut short without a word: their tail was simply not translated)
    if (n > 0x40000) n = 0x40000;
    size_t end = 0;
    for (size_t i = 0; i < n; i++) {
        uint64_t w = ((const uint64_t *)code)[i];
        if (i % 4 == 0) continue;
        if ((w & 0xfff0000000000000ull) == 0xe240000000000000ull && sbits(w, 20, 24) == -8 && end) break;  // bra self
        if (w == 0 && i > 4) break;
        end = i + 1;
    }
    c->lmem_words = c->glsl ? lmem_size((const uint64_t *)code, end, stage == STAGE_COMPUTE ? NULL : sph) : LMEM_WORDS;
    c->smem_words = c->glsl && stage == STAGE_COMPUTE ? smem_size((const uint64_t *)code, end) : 0;
    if (c->smem_words < 0) fail(c, "shared memory: %u bytes is over the device's %u (or its power of two below)", maxwell_cs_shared_bytes, maxwell_cs_shared_max);
    // the flags: a BRA / EXIT that tests them; .CC writes that also set C / V. SYNC / BRK / CONT tests aren't modelled
    // and fail by name, but for F (0): SMP and a few others carry SYNC with it, taken as before (an open question)
    for (size_t i = 0; i < end && !c->fail; i++) {
        if (i % 4 == 0) continue;
        uint64_t w = ((const uint64_t *)code)[i], t12 = w & 0xfff0000000000000ull;
        if (cc_tested(w)) c->cc_tests = true;
        int k = cc_writer(w);
        if (k >= 0 && cc_writers[k].vc) c->cc_vc = true;
        if (((w & 0xfff8000000000000ull) == 0xf0f8000000000000ull || t12 == 0xe340000000000000ull || t12 == 0xe350000000000000ull) &&
            (w & 0x1f) != 15 && (w & 0x1f) != 0)
            fail(c, "%s with flag test %u", t12 == 0xe340000000000000ull ? "brk" : t12 == 0xe350000000000000ull ? "cont" : "sync",
                 (unsigned)(w & 0x1f));
    }
    for (size_t i = 0; i < end && c->cc_tests && !c->fail; i++)
        if (i % 4 && cc_tested(((const uint64_t *)code)[i]) && !cc_cond((int)(((const uint64_t *)code)[i] & 0x1f), c->cc_vc))
            fail(c, "branch on flag test %u", (unsigned)(((const uint64_t *)code)[i] & 0x1f));
    // collect branch targets (labels)
    uint8_t *label = calloc(end + 4, 1);
    label[1] = 1;
    c->xcode = (const uint64_t *)code; c->xlabel = label; c->xend = end;  // (bindless_src; until free(label))
    bool any_branch = false;
    unsigned push_kinds = 0;  // (bit 0 SSY, 1 PBK, 2 PCNT: c->mixed_flow)
    for (size_t i = 0; i < end; i++) {
        if (i % 4 == 0) continue;
        uint64_t w = ((const uint64_t *)code)[i];
        uint32_t pc = (uint32_t)(i * 8);
        uint64_t pk = w & 0xfff0000000000020ull;
        push_kinds |= pk == 0xe290000000000000ull ? 1u : pk == 0xe2a0000000000000ull ? 2u : pk == 0xe2b0000000000000ull ? 4u : 0u;
        bool is_flow = (w & 0xfff0000000000020ull) == 0xe240000000000000ull ||
                       (w & 0xfff0000000000020ull) == 0xe290000000000000ull ||
                       (w & 0xfff0000000000020ull) == 0xe2a0000000000000ull ||
                       (w & 0xfff0000000000020ull) == 0xe2b0000000000000ull;
        if (is_flow) {
            int64_t t = norm_target((int64_t)pc + 8 + sbits(w, 20, 24));
            if (t >= 0 && (size_t)(t / 8) < end) label[t / 8] = 1;
            any_branch = true;
        }
        if ((w & 0xfff0000000000000ull) == 0xe250000000000000ull) {  // BRX: its jump table's targets, else any instruction
            any_branch = true;
            if (!c->glsl || !brx_table_labels(c, code, i, end, blob, max_size, label)) memset(label, 1, end);
        }
        if ((w & 0xfff8000000000000ull) == 0xf0f8000000000000ull || (w & 0xfff0000000000000ull) == 0xe340000000000000ull ||
            (w & 0xfff0000000000000ull) == 0xe350000000000000ull)
            any_branch = true;
        (void)is_branch_target_op;
    }
    c->mixed_flow = (push_kinds & (push_kinds - 1)) != 0;
    if (c->nbrx && !brx_cross_check(c->brx, c->nbrx)) { memset(label, 1, end); c->nbrx = 0; }
    if (c->glsl && maxwell_gmem_ssbo && (stage == STAGE_VERTEX || stage == STAGE_FRAGMENT))
        gss_plan(c, code, end, maxwell_const_data ? maxwell_const_data : blob + max_size, maxwell_const_data ? maxwell_const_size : 1024);
    // A compute shader with BAR is structured on every GPU (unless NXGLUE_DEBUG_FEATURE=static_stacks / NXGLUE_DEBUG_FEATURE=structure say 0):
    // GLSL's barrier() must sit in uniform control flow (GLSL 4.60 8.16, SPIR-V OpControlBarrier). In the state machine
    // the invocations of a group that took different branches before a BAR reach `barrier();` in different turns of the
    // pc loop, which is undefined. Intel Gen9 on Mesa ANV hangs the GPU there (threads wait at the barrier for ever:
    // rcs0 preemption timeout, device lost; fix item 74839); drivers that run a group in lockstep happen to pass. The
    // structured program keeps the game's own control flow around its barriers, which is uniform on the console too.
    bool bar_cs = false;
    if (c->glsl && stage == STAGE_COMPUTE)
        for (size_t i = 0; i < end && !bar_cs; i++)
            bar_cs = i % 4 != 0 && (((const uint64_t *)code)[i] & 0xfff8000000000000ull) == 0xf0a8000000000000ull;
    if (any_branch && c->glsl) {
        static int ss = -1;  // (2: no setting, so the GPU's default, or a BAR compute shader)
        if (ss < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:static_stacks"); ss = e ? atoi(e) != 0 : 2; }
        if (ss == 2 ? maxwell_glsl_structured || bar_cs : ss) {
            c->pop_target = calloc(end + 1, sizeof *c->pop_target);
            c->static_stacks = static_stacks_resolve((const uint64_t *)code, end, label, c->pop_target, c->brx, c->nbrx);
            static unsigned ss_yes, ss_no;  // (a progress line now and then: how many shaders lost their stacks)
            if (c->static_stacks) ss_yes++; else ss_no++;
            if ((ss_yes + ss_no) % 500 == 0)
                fprintf(stderr, "[shader] static stacks: %u branchy shaders resolved, %u kept their stacks (no label %u, paths disagree %u, overflow %u, call / indirect %u, empty pop %u, pop target %u)\n", ss_yes, ss_no, ss_why[1], ss_why[2], ss_why[3], ss_why[4], ss_why[5], ss_why[6]);
        }
    }
    Ast *plan = NULL; SBlock *sblk = NULL; int nsblk = 0; int *blk_of = NULL; Str saved_body = {0};
    if (c->static_stacks) {
        static int st_ = -1;  // (2: no setting)
        if (st_ < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:structure"); st_ = e ? atoi(e) != 0 : 2; }
        bool st = st_ == 2 ? maxwell_glsl_structured || bar_cs : st_ != 0;
        if (st && struct_blocks((const uint64_t *)code, end, label, c->pop_target, c->brx, c->nbrx, &sblk, &nsblk, &blk_of)) {
            plan = ast_build(c, sblk, nsblk);
            c->structured = plan != NULL;
            if (plan) c->struct_vars = plan->nvars;
        }
        static unsigned st_yes, st_no;
        if (st) { if (c->structured) st_yes++; else st_no++;
            if ((st_yes + st_no) % 500 == 0)
                fprintf(stderr, "[shader] structured: %u shaders, %u kept the state machine\n", st_yes, st_no); }
    }
    if (bar_cs && any_branch && !c->structured) {  // (still the state machine: its barrier() is not in uniform control flow)
        static unsigned bar_sm;
        if (bar_sm++ < 8)
            fprintf(stderr, "[shader] a compute shader with a barrier kept the state machine (%s): barrier() outside uniform control flow, a GPU hang on Intel Gen9\n",
                    !c->static_stacks ? "its branch stacks did not resolve, or NXGLUE_DEBUG_FEATURE=static_stacks=0" : "not structured, or NXGLUE_DEBUG_FEATURE=structure=0");
    }
    if (c->glsl && any_branch && !c->structured) {  // the state machine: one case per label, in one OpSwitch
        unsigned ncase = 0;
        for (size_t i = 0; i < end; i++) ncase += i % 4 != 0 && label[i];
        if (ncase > 16383)  // (SPIR-V's limit on an OpSwitch's targets; glslang's output past it doesn't validate)
            fail(c, "state machine: %u cases, over the SPIR-V switch limit of 16383", ncase);
    }
    // translate
    bool dbg = maxwell_dbg_code && blob == maxwell_dbg_code && stage == STAGE_FRAGMENT;
    static int annotate = -1;
    if (annotate < 0) annotate = gfxhost__env_on("NXGLUE_DEBUG_TRACE:save_msl", 0);
    c->branchy = any_branch;
    for (size_t i = 0; i < end && !c->fail; i++) {
        if (i % 4 == 0) continue;
        uint32_t pc = (uint32_t)(i * 8);
        if (c->structured) {
            int bi = blk_of[i];
            if (sblk[bi].first == i) {  // (the block's GLSL on its own; a target of an `ahead` BRX: its dispatch is over)
                saved_body = c->body; c->body = (Str){0};
                for (int k = 0; k < c->nbrx; k++)
                    for (int j = 0; j < c->brx[k].n && c->brx[k].ahead; j++)
                        if (c->brx[k].t[j] == pc) { sp(&c->body, "    brx_t%d = 0u;\n", k); c->uses_brx_t = true; }
            }
            uint64_t w_ = ((const uint64_t *)code)[i], t12_ = w_ & 0xfff0000000000000ull;
            bool flow_ = (w_ & 0xfff0000000000020ull) == 0xe240000000000000ull || t12_ == 0xe300000000000000ull ||
                         (w_ & 0xfff8000000000000ull) == 0xf0f8000000000000ull || t12_ == 0xe340000000000000ull ||
                         t12_ == 0xe350000000000000ull;
            if (flow_ && c->cc_tests && cc_tested(w_)) {  // the branch's flag test, read by its block's end (a_pred)
                sp(&c->body, "    ccb = %s;\n", cc_cond((int)(w_ & 0x1f), c->cc_vc));
                c->uses_ccb = c->uses_cc = true;
            }
            if (!flow_) {
                if (annotate) sp(&c->body, "    // pc %x: %016llx\n", pc, (unsigned long long)w_);
                emit_insn(c, w_, pc);
            }
            if (sblk[bi].last == i) { plan->text[bi] = c->body; c->body = saved_body; }
            info->num_insts++;
            continue;
        }
        if (any_branch && label[i]) sp(&c->body, "  case %uu:\n", pc);
        if (annotate) sp(&c->body, "    // pc %x: %016llx\n", pc, (unsigned long long)((const uint64_t *)code)[i]);
        emit_insn(c, ((const uint64_t *)code)[i], pc);
        if (dbg && pc == maxwell_dbg_pc) {
            int rr = maxwell_dbg_reg % 1000, half = maxwell_dbg_reg / 1000;  // +1000: low f16, +2000: high f16
            c->reg_used[rr] = 1;
            if (half) sp(&c->body, c->glsl ? "    dbgv = unpackHalf2x16(r%d)[%d];\n" : "    dbgv = float(as_type<half2>(r%d)[%d]);\n", rr, half - 1);
            else sp(&c->body, "    dbgv = as_type<float>(r%d);\n", rr);
        }
        info->num_insts++;
    }
    if (stage == STAGE_FRAGMENT && c->omap_depth && c->glsl) {
        int dreg = __builtin_popcount(c->omap_target) + 1;  // (glsl_finish: the register after the colour ones, + 1)
        uint64_t other = 0;
        int k = fs_depth_fragz(c, dreg, &other);
        c->info->depth_class = k ? 1 : 2;
        c->info->depth_other = other;
        c->depth_fragz = k && maxwell_glsl_depth_fragz && !(key && key->depth_keep);
    }
    c->xcode = NULL; c->xlabel = NULL;
    free(label);
    free(c->bl_pidx); free(c->bl_pred); free(c->bl_pop);
    c->bl_pidx = c->bl_pred = c->bl_pop = NULL;
    if (plan) {  // the tree, the blocks' GLSL in it
        if (!c->fail) a_print(plan, plan->main->first, &c->body, 4);
        if (plan->fail) fail(c, "structured control flow: a goto was left");
    }
    ast_free(plan); free(sblk); free(blk_of);
    free(c->pop_target);
    c->pop_target = NULL;
    free(c->gss_slot);
    c->gss_slot = NULL;
    c->brx_vars = c->nbrx;
    free(c->brx);
    c->brx = NULL;
    c->nbrx = 0;
    // (MSL: more textures than sampler slots take a slot table, at a buffer index the vertex stage's streams use)
    if (!c->glsl && stage == STAGE_VERTEX && info->ntex > MSL_MAX_SAMPLERS)
        fail(c, "%d textures in a vertex shader (Metal: %d samplers)", info->ntex, MSL_MAX_SAMPLERS);
    if (c->fail) { free(c->body.buf); free(c); return info; }
    if (c->glsl) return glsl_finish(c, any_branch, dbg);

    // ---------------------------------------------------------- MSL source
    Str s = {0};
    sp(&s, "#include <metal_stdlib>\nusing namespace metal;\n");
    sp(&s, "static inline uint cbr(constant uint4 *cb, uint off) { return cb[off >> 4][(off >> 2) & 3]; }\n");
    sp(&s, "static inline uint bfe_u(uint v, uint ctl) { uint pos = ctl & 0xFFu, len = (ctl >> 8) & 0xFFu; if (len == 0u) return 0u; if (pos >= 32u) return 0u; return extract_bits(v, pos, min(len, 32u - pos)); }\n");
    sp(&s, "static inline uint bfe_s(uint v, uint ctl) { uint pos = ctl & 0xFFu, len = (ctl >> 8) & 0xFFu; if (len == 0u) return 0u; if (pos >= 32u) return (int(v) < 0) ? 0xFFFFFFFFu : 0u; return uint(extract_bits(int(v), pos, min(len, 32u - pos))); }\n");
    sp(&s, "static inline uint bfi(uint ins, uint ctl, uint base) { uint pos = ctl & 0xFFu, len = (ctl >> 8) & 0xFFu; if (len == 0u || pos >= 32u) return base; return insert_bits(base, ins, pos, min(len, 32u - pos)); }\n");
    if (c->shfl_used) sp(&s, "%s\n", maxwell_shfl_fn);  // (shfl_segment)
    sp(&s, "static inline float fswzadd(float a, float b, uint swz, uint lane) { uint m = (swz >> ((lane & 3u) * 2u)) & 3u; float ma = m == 1u ? -1.0f : (m == 3u ? 0.0f : 1.0f); float mb = m == 2u ? -1.0f : 1.0f; return a * ma + b * mb; }\n");
    sp(&s, "static inline uint2 rsc(uint2 c, float4 s) { return (s.x == 1.0f && s.y == 1.0f) ? c : uint2(floor((float2(c) + 0.5f) * s.xy)); }\n");
    sp(&s, "static inline float2 uvs(float2 uv, float4 s) { return (s.z == 1.0f && s.w == 1.0f) ? uv : min(uv, 1.0f) * s.zw; }\n");
    sp(&s, "static inline float2 hx(uint v, uint swz) { if (swz == 1u) return float2(as_type<float>(v)); float2 h = float2(as_type<half2>(v)); return swz == 2u ? h.xx : swz == 3u ? h.yy : h; }\n");
    // merges on half2 lanes rather than with integer masks: on an M1 (macOS 15.0.1) the Metal compiler miscompiled
    // (old & 0xFFFF0000u) | lo in Link's body shader - the merged low half read back as a constant 512.0 and Link
    // rendered white. Same bits either way.
    sp(&s, "static inline uint hpack(float2 r, uint merge, uint old) { if (merge == 1u) return as_type<uint>(r.x); half2 o = as_type<half2>(old), n = half2(r); if (merge == 2u) o.x = n.x; else if (merge == 3u) o.y = n.y; else o = n; return as_type<uint>(o); }\n");
    sp(&s, "static inline uint prmt(uint a, uint b, uint sel) { uint r = 0; for (uint i = 0; i < 4; i++) { uint s = (sel >> (i * 4)) & 7u; uint byte = s < 4 ? (a >> (s * 8)) & 0xFFu : (b >> ((s - 4) * 8)) & 0xFFu; r |= byte << (i * 8); } return r; }\n");

    // inputs/outputs
    if (stage == STAGE_VERTEX) {
        sp(&s, "struct VIn {\n");
        for (int i = 0; i < 32; i++) {
            if (!(c->in_attr_mask & (1u << i))) continue;
            int kind = key ? key->attr_kind[i] : 0;
            sp(&s, "  %s4 a%d [[attribute(%d)]];\n", kind == 1 ? "int" : kind == 2 ? "uint" : "float", i, i);
        }
        sp(&s, "};\n");
        sp(&s, "struct VOut {\n  float4 pos [[position, invariant]];\n");  // depth pre-pass + EQUAL test needs identical positions
        for (int i = 0; i < 32; i++)
            if (c->out_attr_mask & (1u << i)) sp(&s, "  float4 v%d [[user(locn%d)]];\n", i, i);
        if (info->writes_point_size) sp(&s, "  float psize [[point_size]];\n");
        sp(&s, "};\n");
    } else if (stage == STAGE_FRAGMENT) {
        sp(&s, "struct FIn {\n  float4 pos [[position]];\n");
        for (int i = 0; i < 32; i++) {
            if (!(c->in_attr_mask & (1u << i))) continue;
            const char *interp = (c->flat_mask & (1u << i)) ? " [[flat]]" : (c->noperspective_mask & (1u << i)) ? " [[center_no_perspective]]" : "";
            sp(&s, "  float4 v%d [[user(locn%d)]]%s;\n", i, i, interp);
        }
        sp(&s, "};\n");
        sp(&s, "struct FOut {\n");
        for (int rt = 0; rt < 8; rt++) {
            if (!(((c->omap_target | c->omap_bcast) >> (rt * 4)) & 0xF)) continue;
            int kind = key ? key->rt_kind[rt] : 0;
            sp(&s, "  %s4 c%d [[color(%d)]];\n", kind == 1 ? "int" : kind == 2 ? "uint" : "float", rt, rt);
        }
        if (c->omap_depth) { sp(&s, "  float depth [[depth(any)]];\n"); info->writes_depth = true; }
        sp(&s, "};\n");
    }

    // entry point
    Str args = {0};
    for (int i = 0; i < 18; i++)
        if (info->cbuf_mask & (1u << i)) sp(&args, ", constant uint4 *cb%d [[buffer(%d)]]", i, i);
    if (info->uses_gmem) {
        if (info->cbuf_mask & (1u << GMEM_BUFFER_INDEX)) {
            free(args.buf);
            args = (Str){0};  // (was a use after free + double free of args.buf)
            fail(c, "cbuf %d clashes with gmem", GMEM_BUFFER_INDEX);
        }
        sp(&args, ", device uchar *gmem [[buffer(%d)]]", GMEM_BUFFER_INDEX);
    }
    if (c->uses_rscale && stage != STAGE_VERTEX) {
        sp(&args, ", constant float4 *rscale [[buffer(18)]]");
        info->uses_rscale = true;
    }
    // Metal has 16 sampler slots a stage (textures: 31). Up to 16 textures, texture i samples with sampler i. With more
    // (issue #215: a cave floor's fragment shader with 17), the samplers come as one array of the 16 slots and a table
    // (buffer SMAP_BUFFER_INDEX) names each texture's slot: the renderer puts each distinct sampler state the draw uses
    // in a slot of its own, so every texture keeps its own filtering and wrapping (renderer.m sampler_slots).
    bool smap = info->ntex > MSL_MAX_SAMPLERS;  // (not in vertex shaders: refused above)
    if (smap) sp(&args, ", constant uint *smap [[buffer(%d)]], array<sampler, %d> ss [[sampler(0)]]", SMAP_BUFFER_INDEX,
                 MSL_MAX_SAMPLERS);
    for (int i = 0; i < info->ntex; i++) {
        ShaderTexture *t = &info->tex[i];
        const char *tn = tex_type_name(t->type);
        sp(&args, ", %s%s<float> t%d [[texture(%d)]]", t->shadow ? "depth" : "texture", tn, i, i);
        if (!smap) sp(&args, ", sampler s%d [[sampler(%d)]]", i, i);
    }
    if (stage == STAGE_VERTEX) {
        sp(&s, "vertex VOut main0(VIn in [[stage_in]], uint vid [[vertex_id]], uint iid [[instance_id]]%s%s) {\n",
           (maxwell_dbg_vs && blob == maxwell_dbg_vs) ? ", device float4 *dbgout [[buffer(29)]]" : "",
           args.buf ? args.buf : "");
        sp(&s, "  VOut out = {};\n  out.pos = float4(0, 0, 0, 1);\n");
        for (int i = 0; i < 32; i++)
            if (c->out_attr_mask & (1u << i)) sp(&s, "  out.v%d = float4(0, 0, 0, 1);\n", i);
    } else if (stage == STAGE_FRAGMENT) {
        sp(&s, "fragment FOut main0(FIn in [[stage_in]], bool front_facing [[front_facing]]%s%s%s%s) {\n",
           c->uses_lane ? ", uint lane [[thread_index_in_simdgroup]]" : "",
           c->uses_sample_id ? ", uint sample_id [[sample_id]]" : "",
           c->uses_sample_mask ? ", uint sample_mask [[sample_mask]]" : "", args.buf ? args.buf : "");
    } else {
        sp(&s, "kernel void main0(uint3 tid [[thread_position_in_threadgroup]], uint3 ctaid [[threadgroup_position_in_grid]]%s%s) {\n",
           c->uses_lane ? ", uint lane [[thread_index_in_simdgroup]]" : "", args.buf ? args.buf : "");
    }
    free(args.buf);
    if (smap)
        for (int i = 0; i < info->ntex; i++) sp(&s, "  sampler s%d = ss[smap[%d]];\n", i, i);
    for (int i = 0; i < 256; i++)
        if (c->reg_used[i]) sp(&s, "  uint r%d = 0;\n", i);
    for (int i = 0; i < 7; i++)
        if (c->pred_used[i]) sp(&s, "  bool p%d = false;\n", i);
    if (c->uses_cc) sp(&s, "  uint cc = 0; bool ccz = false, ccs = false;\n");
    if (c->uses_ccv) sp(&s, "  uint ccv = 0u;\n");
    if (c->uses_ccb) sp(&s, "  bool ccb = false;\n");
    if (c->uses_local) sp(&s, "  uint lmem[%d] = {};\n", LMEM_WORDS);
    if (dbg) sp(&s, maxwell_dbg_pc == 0xffffffffu ? "  float dbgv = 1.0f;\n" : "  float dbgv = -1.0f;\n");
    if (any_branch) {
        sp(&s, "  uint pc = 8u; uint ssy[16]; uint ssy_n = 0; uint pbk[16]; uint pbk_n = 0; uint pcnt[16]; uint pcnt_n = 0;\n");
        sp(&s, "  bool exit_now = false;\n");
        sp(&s, "  for (uint guard = 0; guard < 100000u; guard++) {\n  switch (pc) {\n");
        sp(&s, "%s", c->body.buf ? c->body.buf : "");
        sp(&s, "    exit_now = true; break;\n  default: exit_now = true; break;\n  }\n  if (exit_now) break;\n  }\n");
    } else {
        sp(&s, "  do {\n%s  } while (false);\n", c->body.buf ? c->body.buf : "");
    }
    if (stage == STAGE_VERTEX) {
        if (key && key->flip_y) sp(&s, "  out.pos.y = -out.pos.y;\n");
        if (key && key->flip_x) sp(&s, "  out.pos.x = -out.pos.x;\n");
        if (key && key->depth_minus_one) sp(&s, "  out.pos.z = (out.pos.z + out.pos.w) * 0.5f;\n");
        if (maxwell_dbg_vs && blob == maxwell_dbg_vs) sp(&s, "  if (iid < 64u && vid < 8u) { dbgout[iid * 8u + vid] = out.pos; dbgout[512u + iid * 8u + vid] = %s; }\n", (c->out_attr_mask & 2u) ? "out.v1" : "float4(0)");
        sp(&s, "  return out;\n}\n");
    } else if (stage == STAGE_FRAGMENT) {
        sp(&s, "  FOut o;\n");
        int r = 0;
        for (int rt = 0; rt < 8; rt++) {
            uint32_t m = (c->omap_target >> (rt * 4)) & 0xF;
            if (!m) continue;
            int kind = key ? key->rt_kind[rt] : 0;
            for (int comp = 0; comp < 4; comp++) {
                if (!(m & (1u << comp))) continue;
                if (dbg) {
                    sp(&s, comp == 3 ? "  o.c%d[%d] = 1.0f;\n" : "  o.c%d[%d] = dbgv;\n", rt, comp);
                } else if (r < 256 && c->reg_used[r]) {
                    if (kind == 0 || kind == 3 || kind == 4) sp(&s, "  o.c%d[%d] = as_type<float>(r%d);\n", rt, comp, r);
                    else sp(&s, "  o.c%d[%d] = r%d;\n", rt, comp, r);
                } else {
                    sp(&s, "  o.c%d[%d] = 0;\n", rt, comp);
                }
                r++;
            }
        }
        for (int rt = 1; rt < 8 && c->omap_bcast; rt++) {  // (MRT off: target 0's registers, as the GLSL)
            uint32_t m = (c->omap_bcast >> (rt * 4)) & 0xF;
            int kind = key ? key->rt_kind[rt] : 0;
            for (int comp = 0, q = 0; comp < 4; comp++) {
                if (!(m & (1u << comp))) continue;
                if (dbg) sp(&s, comp == 3 ? "  o.c%d[%d] = 1.0f;\n" : "  o.c%d[%d] = dbgv;\n", rt, comp);
                else if (c->reg_used[q]) {
                    if (kind == 0 || kind == 3 || kind == 4) sp(&s, "  o.c%d[%d] = as_type<float>(r%d);\n", rt, comp, q);
                    else sp(&s, "  o.c%d[%d] = r%d;\n", rt, comp, q);
                } else sp(&s, "  o.c%d[%d] = 0;\n", rt, comp);
                q++;
            }
        }
        if (c->omap_depth) {
            if (c->reg_used[r + 1]) sp(&s, "  o.depth = as_type<float>(r%d);\n", r + 1);
            else sp(&s, "  o.depth = in.pos.z;\n");
        }
        sp(&s, "  return o;\n}\n");
    } else {
        sp(&s, "  return;\n}\n");
    }
    info->msl = s.buf;
    info->attr_mask = c->in_attr_mask;
    info->out_mask = stage == STAGE_FRAGMENT ? c->omap_target | c->omap_bcast : c->out_attr_mask;
    info->mrt_bcast = c->omap_bcast != 0;
    free(c->body.buf);
    free(c);
    return info;
}

void maxwell_free(ShaderInfo *s) {
    if (!s) return;
    free(s->msl);
    free(s);
}

void maxwell_disassemble(const uint8_t *code, size_t max_size, int stage, void *file) {
    (void)code; (void)max_size; (void)stage; (void)file;
}
