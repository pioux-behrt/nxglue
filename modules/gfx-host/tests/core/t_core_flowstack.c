// tests/core/t_core_flowstack.c: SSY / PBK / PCNT share one stack on the GPU (translate.c stack_push / stack_pop). A
// hand-encoded loop that BRKs out of an SSY region, then SYNCs the outer SSY: its entries carry the other stacks'
// depths and each pop restores them (GLSL arrays, GLSL variables, MSL); a program with one kind keeps the plain
// entries; static stacks (structured) need neither. No GPU, no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <string.h>
#include "shader.h"
#include "../util/mx.h"

static uint8_t blob[4096];
static int word(int i) { return i + i / 3 + 1; }  // (mx_code: a scheduling word before every three instructions)
static uint64_t rel(int from, int to) { return (uint64_t)((word(to) - word(from) - 1) * 8 & 0xffffff) << 20; }
static uint64_t ssy(int at, int to) { return 0xe290000000000000ull | rel(at, to); }
static uint64_t pbk(int at, int to) { return 0xe2a0000000000000ull | rel(at, to); }
static uint64_t bra(int at, int to) { return 0xe24000000000000full | rel(at, to) | MX_PT; }
static uint64_t brk_p0(void) { return 0xe34000000000000full; }  // @P0 BRK
static uint64_t sync_(void) { return 0xf0f800000000000full | MX_PT; }

static ShaderInfo *tr(const uint64_t *code, int n, bool glsl) {
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = glsl;
    uint32_t sz = mx_stage_blob(blob, MX_FRAGMENT, code, n, 0xF);
    return maxwell_translate(blob, sz, STAGE_FRAGMENT, &k);
}
// 0 SSY out; 1 PBK after; 2 SSY in; 3 @P0 BRK; 4 SYNC; 5 in: BRA 2; 6 after: SYNC; 7 out: r0..r3, EXIT
static ShaderInfo *mixed(bool glsl) {
    const uint64_t code[] = { ssy(0, 7), pbk(1, 6), ssy(2, 5), brk_p0(), sync_(), bra(5, 2), sync_(),
                              mx_mov32i(0, 0), mx_mov32i(1, 0), mx_mov32i(2, 0), mx_mov32i(3, 0x3f800000u), mx_exit() };
    return tr(code, 12, glsl);
}
// one kind: 0 SSY out; 1 SYNC; 2 out: r0..r3, EXIT
static ShaderInfo *single(bool glsl) {
    const uint64_t code[] = { ssy(0, 2), sync_(), mx_mov32i(0, 0), mx_mov32i(1, 0), mx_mov32i(2, 0), mx_mov32i(3, 0x3f800000u), mx_exit() };
    return tr(code, 7, glsl);
}

static void t_arrays(void) {
    maxwell_glsl_stack_vars = false;
    ShaderInfo *si = mixed(true);
    CHECK(si && si->msl);
    if (!si || !si->msl) return;
    CHECK(strstr(si->msl, "ssy[ssy_n++] = (") && strstr(si->msl, "((pbk_n & 31u) << 20) | ((pcnt_n & 31u) << 25))"));
    CHECK(strstr(si->msl, "pbk[pbk_n++] = (") && strstr(si->msl, "((ssy_n & 31u) << 20) | ((pcnt_n & 31u) << 25))"));
    // BRK restores the SSY depth at the PBK push: the inner SSY is gone; the outer SYNC then pops the outer entry
    CHECK(strstr(si->msl, "{ uint e_ = pbk[--pbk_n]; ssy_n = (e_ >> 20) & 31u; pcnt_n = (e_ >> 25) & 31u; pc = e_ & 0xfffffu; } continue;"));
    CHECK(strstr(si->msl, "{ uint e_ = ssy[--ssy_n]; pbk_n = (e_ >> 20) & 31u; pcnt_n = (e_ >> 25) & 31u; pc = e_ & 0xfffffu; } continue;"));
    maxwell_free(si);
}
static void t_vars(void) {
    maxwell_glsl_stack_vars = true;
    ShaderInfo *si = mixed(true);
    CHECK(si && si->msl);
    if (!si || !si->msl) return;
    CHECK(strstr(si->msl, "{ uint i_ = (ssy_n++) & 15u; uint e_ = (") && strstr(si->msl, "if (i_ == 0u) ssy0 = e_;"));
    CHECK(strstr(si->msl, "{ uint i_ = (--pbk_n) & 15u; uint e_ = i_ == 0u ? pbk0 : "));
    CHECK(strstr(si->msl, "pbk15; ssy_n = (e_ >> 20) & 31u; pcnt_n = (e_ >> 25) & 31u; pc = e_ & 0xfffffu; } continue;"));
    maxwell_free(si);
}
static void t_msl(void) {
    ShaderInfo *si = mixed(false);
    CHECK(si && si->msl);
    if (!si || !si->msl) return;
    CHECK(strstr(si->msl, "ssy[ssy_n++] = (") && strstr(si->msl, "{ uint e_ = pbk[--pbk_n]; ssy_n = (e_ >> 20) & 31u;"));
    maxwell_free(si);
}
// one kind: the old plain entries, in both GLSL forms
static void t_single_plain(void) {
    maxwell_glsl_stack_vars = false;
    ShaderInfo *si = single(true);
    CHECK(si && si->msl);
    if (si && si->msl) CHECK(strstr(si->msl, "pc = ssy[--ssy_n]; continue;") && !strstr(si->msl, "uint e_") && !strstr(si->msl, "<< 20"));
    maxwell_free(si);
    maxwell_glsl_stack_vars = true;
    si = single(true);
    CHECK(si && si->msl);
    if (si && si->msl) CHECK(strstr(si->msl, "pc = i_ == 0u ? ssy0 : ") && !strstr(si->msl, "uint e_"));
    maxwell_free(si);
}
// static stacks (structured): the pops are resolved jumps, no stacks at all
static void t_static(void) {
    maxwell_glsl_structured = true;
    ShaderInfo *si = mixed(true);
    CHECK(si && si->msl);
    if (si && si->msl) CHECK(!strstr(si->msl, "ssy_n") && !strstr(si->msl, "e_ >> 20"));
    maxwell_free(si);
    maxwell_glsl_structured = false;
}

static const th_case cases[] = {
    TH_CASE(t_arrays, "SSY/PBK/PCNT one stack: GLSL arrays"),
    TH_CASE(t_vars, "SSY/PBK/PCNT one stack: GLSL variables"),
    TH_CASE(t_msl, "SSY/PBK/PCNT one stack: MSL"),
    TH_CASE(t_single_plain, "one kind: plain entries"),
    TH_CASE(t_static, "static stacks: no stacks"),
};
TH_MAIN(cases)
