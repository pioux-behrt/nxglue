// tests/core/t_core_handlearms.c: bindless handles that reach their lookup over a label (translate.c bindless_arms):
// hand-encoded fragment programs (tests/util/mx.h) whose TEX.B handle is loaded on branch arms or by a predicated
// pair, the GLSL text checked: one source = a plain bound slot, several = a select on hsel<h>, any other source on a
// path still fails by name. Each test runs in its own child (th.h), so the settings read once stay per test.
// No GPU, no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <stdlib.h>
#include <string.h>
#include "shader.h"
#include "../util/mx.h"
#include "../../src/nvn/nxglue_debug.h"

static uint8_t blob[8192];
// MOV Rd, c[s][off] (0x4c98..): d 0-7, offset / 4 at 20-33, slot 34-38, lane mask 39-42
static uint64_t movc(int d, int s, uint32_t off) {
    return 0x4c98000000000000ull | 0xFull << 39 | (uint64_t)s << 34 | (uint64_t)(off / 4) << 20 | MX_PT | (uint64_t)d;
}
// the guard (bits 16-19): predicate p, negated n
static uint64_t at(uint64_t w, int p, int n) { return (w & ~(0xFull << 16)) | (uint64_t)(p | n << 3) << 16; }
// TEX.B Rd, Ra, Rb, 2D, .LZ, rgba: handle Rb, coordinates Ra, Ra + 1
static uint64_t texb(int d, int a, int b) {
    return 0xdeb8000000000000ull | 1ull << 37 | 0xFull << 31 | 2ull << 28 | (uint64_t)b << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
}
// ISETP.NE.AND Pp, PT, Ra, RZ, PT (0x5b60.., compare 49-51: 5 NE, signed 48)
static uint64_t isetp_ne(int p, int a) {
    return 0x5b60000000000000ull | 5ull << 49 | 1ull << 48 | 7ull << 39 | 0xFFull << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)p << 3 | 7;
}
static uint64_t iadd32i(int d, int a, uint32_t imm) { return 0x1c00000000000000ull | (uint64_t)imm << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d; }
// instruction i's pc (mx_code: a scheduling word before every three) and a BRA from instruction i to instruction t
static uint32_t ipc(int i) { return (uint32_t)(i + i / 3 + 1) * 8; }
static uint64_t bra(int i, int t) {
    uint32_t off = (ipc(t) - ipc(i) - 8) & 0xFFFFFF;
    return 0xe240000000000000ull | (uint64_t)off << 20 | MX_PT | 0xF;
}

static ShaderInfo *frag(const uint64_t *code, int n) {
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = true;
    uint32_t sz = mx_stage_blob(blob, MX_FRAGMENT, code, n, 0xF);
    return maxwell_translate(blob, sz, STAGE_FRAGMENT, &k);
}
static int count(const char *s, const char *what) {
    int n = 0;
    for (const char *p = strstr(s, what); p; p = strstr(p + 1, what)) n++;
    return n;
}

// if (r1 != 0) R4 = c[2][0x20] else R4 = c[2][0x28]; TEX.B R0, R2, R4: two constant arms, a select between bound
// slots 0 and 1 (hsel4 set after each load), no pool slot
static int prog_two_arms(uint64_t *c, uint32_t a, uint32_t b) {
    int n = 0;
    c[n++] = isetp_ne(0, 1);            // 0
    c[n++] = at(bra(1, 4), 0, 0);       // 1: @P0 BRA 4
    c[n++] = movc(4, 2, b);             // 2
    c[n++] = bra(3, 5);                 // 3: BRA 5
    c[n++] = movc(4, 2, a);             // 4
    c[n++] = texb(0, 2, 4);             // 5
    c[n++] = mx_exit();                 // 6
    return n;
}
static void t_two_arms_select(void) {
    uint64_t c[16];
    int n = prog_two_arms(c, 0x20, 0x28);
    ShaderInfo *si = frag(c, n);
    CHECK(si && si->msl);
    CHECK(si->ntex == 2);
    CHECK(!si->tex[0].bindless && !si->tex[0].pool && !si->tex[1].pool);
    uint32_t o0 = si->tex[0].handle_offset, o1 = si->tex[1].handle_offset;
    CHECK((o0 == 0x20 && o1 == 0x28) || (o0 == 0x28 && o1 == 0x20));
    CHECK(strstr(si->msl, "uint hsel4 = 0u;"));
    CHECK(strstr(si->msl, "hsel4 = 131104u;") && strstr(si->msl, "hsel4 = 131112u;"));  // 2 << 16 | 0x20 / 0x28
    CHECK(count(si->msl, "if (hsel4 == ") == 1 && strstr(si->msl, "} else {  // hsel4 == "));
    CHECK(count(si->msl, "texture") >= 2);
    maxwell_free(si);
}
// NXGLUE_DEBUG_FEATURE=handle_arms=0: fails by name, as before
static void t_two_arms_setting_off(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_FEATURE:handle_arms", "0");
    uint64_t c[16];
    int n = prog_two_arms(c, 0x20, 0x28);
    ShaderInfo *si = frag(c, n);
    CHECK(si && !si->msl);
    CHECK(!strcmp(si->error, "bindless tex: handle from a label between the handle and its use"));
    maxwell_free(si);
}
// the same word on both arms: one bound slot, no select
static void t_two_arms_same(void) {
    uint64_t c[16];
    int n = prog_two_arms(c, 0x30, 0x30);
    ShaderInfo *si = frag(c, n);
    CHECK(si && si->msl);
    CHECK(si->ntex == 1 && si->tex[0].handle_offset == 0x30 && !si->tex[0].pool);
    CHECK(!strstr(si->msl, "hsel"));
    maxwell_free(si);
}
// the structured (Mali) set gives the same select inside its if / else blocks
static void t_two_arms_structured(void) {
    maxwell_glsl_structured = true;
    uint64_t c[16];
    int n = prog_two_arms(c, 0x20, 0x28);
    ShaderInfo *si = frag(c, n);
    CHECK(si && si->msl);
    CHECK(!strstr(si->msl, "switch (pc)"));
    CHECK(si->ntex == 2 && strstr(si->msl, "if (hsel4 == "));
    maxwell_free(si);
}
// a handle from a uniform buffer on one arm and c[2] on the other: both are constant sources
static void t_arms_ubo_and_table(void) {
    uint64_t c[16];
    int n = 0;
    c[n++] = isetp_ne(0, 1);
    c[n++] = at(bra(1, 4), 0, 0);
    c[n++] = movc(4, 3, 0x10);          // uniform buffer 0, 0x10
    c[n++] = bra(3, 5);
    c[n++] = movc(4, 2, 0x20);
    c[n++] = texb(0, 2, 4);
    c[n++] = mx_exit();
    ShaderInfo *si = frag(c, n);
    CHECK(si && si->msl && si->ntex == 2);
    int ub = si->tex[0].bindless ? 0 : 1;
    CHECK(si->tex[ub].bindless && si->tex[ub].bindless_cbuf == 3 && si->tex[ub].bindless_offset == 0x10);
    CHECK(!si->tex[1 - ub].bindless && si->tex[1 - ub].handle_offset == 0x20);
    CHECK(strstr(si->msl, "hsel4 = 196624u;"));  // 3 << 16 | 0x10
    maxwell_free(si);
}
// one arm computes its handle (L1b): with pool lookups off it fails by name, the path's reason added and marked Tier C
static int prog_arm_computed(uint64_t *c) {
    int n = 0;
    c[n++] = isetp_ne(0, 1);
    c[n++] = at(bra(1, 4), 0, 0);
    c[n++] = iadd32i(4, 5, 0x10);       // computed
    c[n++] = bra(3, 5);
    c[n++] = movc(4, 2, 0x20);
    c[n++] = texb(0, 2, 4);
    c[n++] = mx_exit();
    return n;
}
static void t_arm_computed(void) {
    uint64_t c[16];
    int n = prog_arm_computed(c);
    ShaderInfo *si = frag(c, n);
    CHECK(si && !si->msl);
    CHECK(!strcmp(si->error, "bindless tex: handle from a label between the handle and its use (a path: a computed handle) (Tier C, pool lookups off)"));
    maxwell_free(si);
}
// ... and with pool lookups on, one pool slot: the register's value captured just before the lookup, no select
static void t_arm_computed_pool(void) {
    maxwell_pool_textures = true;
    uint64_t c[16];
    int n = prog_arm_computed(c);
    ShaderInfo *si = frag(c, n);
    CHECK(si && si->msl);
    CHECK(si->ntex == 1 && si->tex[0].pool && !si->tex[0].bindless);
    CHECK(count(si->msl, "    ph0 = r4;") == 1 && !strstr(si->msl, "hsel4"));
    maxwell_free(si);
}
// two lookups of one label-between register share a pool slot, each capturing the value again
static void t_pool_shared_slot(void) {
    maxwell_pool_textures = true;
    uint64_t c[16];
    int n = prog_arm_computed(c) - 1;
    c[n++] = iadd32i(4, 4, 0x1);        // a new value (an ALU writer, after the label: still one register)
    { int i = n; c[n++] = bra(i, i + 1); }  // a label before the second lookup
    c[n++] = texb(0, 2, 4);
    c[n++] = mx_exit();
    ShaderInfo *si = frag(c, n);
    CHECK(si && si->msl);
    CHECK(si->ntex == 1 && si->tex[0].pool);
    CHECK(count(si->msl, "    ph0 = r4;") == 2);
    maxwell_free(si);
}
// NXGLUE_DEBUG_FEATURE=handle_arms=0 with pool lookups on: a label-between handle takes the pool too
static void t_arms_off_pool(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_FEATURE:handle_arms", "0");
    maxwell_pool_textures = true;
    uint64_t c[16];
    int n = prog_two_arms(c, 0x20, 0x28);
    ShaderInfo *si = frag(c, n);
    CHECK(si && si->msl);
    CHECK(si->ntex == 1 && si->tex[0].pool && !strstr(si->msl, "hsel4"));
    maxwell_free(si);
}
// @P0 R4 = c[2][0x20]; @!P0 R4 = c[2][0x58]; a label; TEX.B: the pair covers every case (hsel4 set under each guard)
static int prog_pair(uint64_t *c, bool break_pair) {
    int n = 0;
    c[n++] = isetp_ne(0, 1);                         // 0
    c[n++] = at(movc(4, 2, 0x20), 0, 0);             // 1: @P0
    if (break_pair) c[n++] = isetp_ne(0, 6);         // (P0 written again between the two)
    c[n++] = at(movc(4, 2, 0x58), 0, 1);             // @!P0
    int b = n;
    c[n++] = at(bra(b, b + 1), 1, 0);                // @P1 BRA next: a label before the lookup
    c[n++] = texb(0, 2, 4);
    c[n++] = mx_exit();
    return n;
}
static void t_predicated_pair(void) {
    uint64_t c[16];
    int n = prog_pair(c, false);
    ShaderInfo *si = frag(c, n);
    CHECK(si && si->msl && si->ntex == 2);
    CHECK(strstr(si->msl, "if (p0) hsel4 = 131104u;") && strstr(si->msl, "if (!p0) hsel4 = 131160u;"));
    CHECK(strstr(si->msl, "if (hsel4 == "));
    maxwell_free(si);
}
// the predicate rewritten between the pair: the open case goes on to the entry, where no load is
static void t_predicated_pair_broken(void) {
    uint64_t c[16];
    int n = prog_pair(c, true);
    ShaderInfo *si = frag(c, n);
    CHECK(si && !si->msl);
    CHECK(!strcmp(si->error, "bindless tex: handle from a label between the handle and its use (a path: no writer before it) (Tier C, pool lookups off)"));
    maxwell_free(si);
}
// a lookup in a loop whose handle is loaded before it: the back edge brings the same load, one bound slot
static void t_loop_one_source(void) {
    uint64_t c[16];
    int n = 0;
    c[n++] = movc(4, 2, 0x38);          // 0
    c[n++] = mx_mov32i(1, 3);           // 1
    c[n++] = texb(8, 2, 4);             // 2: loop head (label)
    c[n++] = iadd32i(1, 1, 1);   // 3 (r1 changes)
    c[n++] = isetp_ne(0, 1);            // 4
    c[n++] = at(bra(5, 2), 0, 0);       // 5: @P0 BRA 2
    c[n++] = mx_exit();                 // 6
    ShaderInfo *si = frag(c, n);
    CHECK(si && si->msl);
    CHECK(si->ntex == 1 && si->tex[0].handle_offset == 0x38 && !strstr(si->msl, "hsel"));
    maxwell_free(si);
}
// MSL keeps the old failure (the select is GLSL only)
static void t_msl_unchanged(void) {
    maxwell_pool_textures = true;  // (pool lookups are GLSL only too)
    uint64_t c[16];
    int n = prog_two_arms(c, 0x20, 0x28);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    uint32_t sz = mx_stage_blob(blob, MX_FRAGMENT, c, n, 0xF);
    ShaderInfo *si = maxwell_translate(blob, sz, STAGE_FRAGMENT, &k);
    CHECK(si && !si->msl && strstr(si->error, "label between"));
    maxwell_free(si);
}
// S2R Rd, SR (0xf0c8..): system register 20-27
static uint64_t s2r(int d, int sr) { return 0xf0c8000000000000ull | (uint64_t)sr << 20 | MX_PT | (uint64_t)d; }
// SUST.B.P.RGBA (0xeb20..): data Rd 0-7, coordinates Ra 8-15, mask 20-23, dim 33-35, handle Rc 39-46
static uint64_t sustb(int d, int a, int h, int dim) {
    return 0xeb20000000000000ull | (uint64_t)h << 39 | (uint64_t)dim << 33 | 0xFull << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
}
// a compute shader's SUST.B whose handle (c[2][0x120], image slot 0) is loaded at the start, then thread ids (S2R) and a
// branch before the store: S2R writes Rd alone, and the handle is traced over the label to its one load (one game's
// 3D-image compute shaders)
static void t_sust_over_label(void) {
    maxwell_storage_images = true;
    uint64_t c[16];
    int n = 0;
    c[n++] = movc(7, 2, 0x120);         // 0
    c[n++] = s2r(0, 0x21);              // 1
    c[n++] = isetp_ne(0, 0);            // 2
    c[n++] = at(bra(3, 5), 0, 0);       // 3: @P0 BRA 5
    c[n++] = mx_mov32i(0, 1);           // 4
    c[n++] = sustb(0, 4, 7, 3);         // 5: label
    c[n++] = mx_exit();                 // 6
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = true;
    uint32_t sz = mx_compute_blob(blob, c, n);
    ShaderInfo *si = maxwell_translate(blob, sz, STAGE_COMPUTE, &k);
    CHECK(si && si->msl);
    CHECK(si->nimg == 1 && si->img[0].bindless_cbuf == 2 && si->img[0].bindless_offset == 0x120);
    CHECK(strstr(si->msl, "imageStore(img0"));
    maxwell_free(si);
}
// the same with two different loads on the arms: fails by name (no select for stores)
static void t_sust_two_sources(void) {
    maxwell_storage_images = true;
    uint64_t c[16];
    int n = 0;
    c[n++] = isetp_ne(0, 1);            // 0
    c[n++] = at(bra(1, 4), 0, 0);       // 1: @P0 BRA 4
    c[n++] = movc(7, 2, 0x128);         // 2
    c[n++] = bra(3, 5);                 // 3: BRA 5
    c[n++] = movc(7, 2, 0x120);         // 4
    c[n++] = sustb(0, 4, 7, 3);         // 5
    c[n++] = mx_exit();                 // 6
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = true;
    uint32_t sz = mx_compute_blob(blob, c, n);
    ShaderInfo *si = maxwell_translate(blob, sz, STAGE_COMPUTE, &k);
    CHECK(si && !si->msl && !strcmp(si->error, "bindless sust: handle from 2 sources over a label"));
    maxwell_free(si);
}
// a TEXS into R28, R29 (and R20, R21) between a handle's load into R31 and its TEX.B: the S form writes two pairs, not
// R28 .. R31, so the handle is still the load's
static void t_texs_pair_not_handle(void) {
    uint64_t c[16];
    int n = 0;
    c[n++] = movc(31, 2, 0x28);         // 0
    c[n++] = mx_texs_2d(28, 20, 2, 3, 0x8);  // 1
    c[n++] = texb(0, 2, 31);            // 2
    c[n++] = mx_exit();                 // 3
    ShaderInfo *si = frag(c, n);
    CHECK(si && si->msl);
    maxwell_free(si);
}

static const th_case cases[] = {
    TH_CASE(t_two_arms_select, "bindless_arms select"),
    TH_CASE(t_two_arms_setting_off, "NXGLUE_DEBUG_FEATURE:handle_arms"),
    TH_CASE(t_two_arms_same, "bindless_arms one source"),
    TH_CASE(t_two_arms_structured, "bindless_arms structured"),
    TH_CASE(t_arms_ubo_and_table, "bindless_arms uniform buffer + c[2]"),
    TH_CASE(t_arm_computed, "bindless_arms non-constant path"),
    TH_CASE(t_arm_computed_pool, "L1b pool lookup"),
    TH_CASE(t_pool_shared_slot, "L1b pool slot shared"),
    TH_CASE(t_arms_off_pool, "L1b pool lookup, arms off"),
    TH_CASE(t_predicated_pair, "bindless_arms predicated pair"),
    TH_CASE(t_predicated_pair_broken, "bindless_arms predicated pair"),
    TH_CASE(t_loop_one_source, "bindless_arms loop"),
    TH_CASE(t_msl_unchanged, "bindless_arms GLSL only"),
    TH_CASE(t_sust_over_label, "SUST.B handle over a label, S2R"),
    TH_CASE(t_sust_two_sources, "SUST.B two sources"),
    TH_CASE(t_texs_pair_not_handle, "TEXS writes two pairs"),
};
TH_MAIN(cases)
