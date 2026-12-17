// tests/capture/keytest.c: the shader key separates vertex formats a vertex shader reads differently
// ("no attribute facts: the shader key already holds the vertex format"; CONTRACTS §7 synthetic shader input). One
// hand-encoded vertex shader (mx.h; no game code) loads generic attribute 0 and moves its bits in a loop: four
// rounds of take the low byte, shift the result left by 8, or the byte in, shift the source right by 8. Fed by a
// normalized format (UNORM, attr_kind 0: the shader sees the float's bits) or an integer one (UINT, attr_kind 2: the
// integer itself), the same code computes different things, so the two translations and keys must differ; two
// normalized formats (8 and 16 bits: both floats to the shader) must give the same translation.
//   keytest            exit 0 when every check passes; prints one "ok:" or "FAIL:" line per check
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvn/maxwell/shader.h"
#include "nvn/vulkan/vtx_kind.h"
#include "mx.h"

// NVN vertex formats (the values src/nvn/vulkan/exec.c vertex_format maps to Vulkan)
enum { F_R8_UNORM = 0x01, F_R8_UINT = 0x03, F_R8_SINT = 0x04, F_R16_UNORM = 0x06, F_R32_UINT = 0x0B };

// the loop's instructions (masks from src/nvn/maxwell/translate.c emit_insn, cited per helper)
// IADD32I (0x1c.., mask 0xfe..): d 0-7, a 8-15, imm32 20-51
static uint64_t mx_iadd32i(int d, int a, uint32_t imm) { return 0x1c00000000000000ull | (uint64_t)imm << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d; }
// LOP reg (0x5c40.., mask 0xfff8): op 41-42 (1 OR), b reg 20-27, predicate result 48-50 (PT: none)
static uint64_t mx_or(int d, int a, int b) { return 0x5c40000000000000ull | 1ull << 41 | 7ull << 48 | (uint64_t)b << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d; }
// (AND32I, SHL and SHR immediate: mx.h)
// ISETP immediate (0x366.., mask 0xfef0): compare 49-51 (1 LT), signed 48, combine pred 39-41 (PT), op 45-46 (AND),
// p 3-5, q 0-2 (PT), a 8-15, imm 20-38
static uint64_t mx_isetp_lt(int p, int a, uint32_t imm) {
    return 0x3660000000000000ull | 1ull << 49 | 7ull << 39 | (uint64_t)imm << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)p << 3 | 7ull;
}
// @P<p> BRA (0xe24.., mask 0xfff0..0020): offset sbits 20-43 relative to pc + 8, guard 16-19, CC.T 0-4
static uint64_t mx_bra_if(int p, int32_t off) { return 0xe240000000000000ull | ((uint64_t)(uint32_t)off & 0xFFFFFF) << 20 | (uint64_t)p << 16 | 0xfull; }
// the byte pc of instruction i in mx_code's layout (a scheduling word before every three)
static int32_t pc_of(int i) { return (i + i / 3 + 1) * 8; }

enum { LOOP = 3, BRA = 9 };
static uint32_t vs_blob(uint8_t *out) {
    uint64_t v[] = {
        mx_ald(0, 0x80, 1),          // 0: r0 = a0.x (as bits)
        mx_mov32i(1, 0),             // 1: r1 = 0, the result
        mx_mov32i(2, 0),             // 2: r2 = 0, the round
        mx_and32i(3, 0, 0xff),       // 3: loop: r3 = r0 & 0xff
        mx_shl(1, 1, 8),             // 4: r1 <<= 8
        mx_or(1, 1, 3),              // 5: r1 |= r3
        mx_shr(0, 0, 8),             // 6: r0 >>= 8
        mx_iadd32i(2, 2, 1),         // 7: r2 += 1
        mx_isetp_lt(0, 2, 4),        // 8: p0 = r2 < 4
        0,                           // 9: @p0 BRA loop (filled below)
        mx_mov32i(4, 0), mx_mov32i(5, 0), mx_mov32i(6, 0), mx_mov32i(7, 0x3f800000),
        mx_ast(4, 0x70, 4),          // position (0, 0, 0, 1)
        mx_ast(1, 0x80, 1),          // varying 0.x = the moved bits
        mx_exit(),
    };
    v[BRA] = mx_bra_if(0, pc_of(LOOP) - (pc_of(BRA) + 8));
    return mx_stage_blob(out, MX_VERTEX, v, (int)(sizeof v / sizeof v[0]), 0);
}

static int fails;
static void check(int c, const char *what) {
    printf("%s: %s\n", c ? "ok" : "FAIL", what);
    if (!c) fails++;
}

static char *translate(const uint8_t *blob, uint32_t n, uint8_t kind, uint8_t glsl) {
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.attr_kind[0] = kind;
    k.glsl = glsl;
    ShaderInfo *s = maxwell_translate(blob, n, STAGE_VERTEX, &k);
    char *t = s && s->msl ? strdup(s->msl) : NULL;
    if (s) maxwell_free(s);
    return t;
}

int main(void) {
    static uint8_t blob[4096];
    uint32_t n = vs_blob(blob);
    for (uint8_t glsl = 0; glsl < 2; glsl++) {
        const char *lang = glsl ? "GLSL" : "MSL";
        char *unorm = translate(blob, n, (uint8_t)vtx_attr_kind(F_R8_UNORM), glsl),
             *unorm16 = translate(blob, n, (uint8_t)vtx_attr_kind(F_R16_UNORM), glsl),
             *uint_ = translate(blob, n, (uint8_t)vtx_attr_kind(F_R8_UINT), glsl);
        char what[160];
        snprintf(what, sizeof what, "%s: the loop shader translates for both kinds", lang);
        check(unorm && uint_ && unorm16, what);
        if (!unorm || !uint_ || !unorm16) continue;
        if (getenv("KEYTEST_DUMP")) printf("---- %s, UNORM\n%s\n---- %s, UINT\n%s\n", lang, unorm, lang, uint_);
        snprintf(what, sizeof what, "%s: a backward branch (the loop) is in the translation", lang);
        check(strstr(unorm, "pc = ") != NULL, what);
        snprintf(what, sizeof what, "%s: UNORM (float) and UINT inputs give different translations", lang);
        check(strcmp(unorm, uint_) != 0, what);
        const char *fdecl = glsl ? "in vec4 a0;" : "float4 a0", *udecl = glsl ? "in uvec4 a0;" : "uint4 a0";
        snprintf(what, sizeof what, "%s: the input is declared float for UNORM (%s) and unsigned for UINT (%s)", lang, fdecl, udecl);
        check(strstr(unorm, fdecl) && strstr(uint_, udecl), what);
        snprintf(what, sizeof what, "%s: two normalized formats (UNORM8, UNORM16) give the same translation", lang);
        check(strcmp(unorm, unorm16) == 0, what);
        free(unorm), free(unorm16), free(uint_);
    }
    // the format -> kind table the executor builds the key with (vtx_kind.h)
    check(vtx_attr_kind(F_R8_UNORM) == 0 && vtx_attr_kind(F_R16_UNORM) == 0, "normalized formats are float to the shader");
    check(vtx_attr_kind(F_R8_UINT) == 2 && vtx_attr_kind(F_R32_UINT) == 2, "UINT formats are unsigned to the shader");
    check(vtx_attr_kind(F_R8_SINT) == 1, "SINT formats are signed to the shader");
    // the keys themselves: the content key hashes the whole vertex key (src/nvn/vulkan/exec.c prog_content_key), so
    // keys that differ in attr_kind name different programs
    ShaderKey a, b;
    memset(&a, 0, sizeof a), memset(&b, 0, sizeof b);
    a.attr_kind[0] = (uint8_t)vtx_attr_kind(F_R8_UNORM);
    b.attr_kind[0] = (uint8_t)vtx_attr_kind(F_R8_UINT);
    check(memcmp(&a, &b, sizeof a) != 0, "the vertex keys of UNORM and UINT input differ");
    // CONTRACTS §8's emit-vs-fullscreen (mx.h): the vertex index in, uv to generic 0, the position from it
    {
        static uint8_t fsb[0x400];
        uint32_t n = mx_vs_fullscreen(fsb);
        char *g = translate(fsb, n + 0x100, 0, 1);
        check(g != NULL, "emit-vs-fullscreen translates (GLSL)");
        check(g && strstr(g, "gl_VertexIndex") && strstr(g, "0x40000000u") && strstr(g, "0xbf800000u") &&
                  strstr(g, "gl_Position"),
              "emit-vs-fullscreen reads the vertex index and writes the position from uv * 2 - 1");
        free(g);
    }
    printf("keytest: %s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
