// SPDX-License-Identifier: MIT
// make abi-check: the A32 marshalling of tools/gen_a32_thunks.py places AAPCS32 arguments where the entry points
// read them (tests/data/nvn_signatures.tsv, column a32). Built against the generated header (A32_SIGS).
#include <stdio.h>
#include A32_SIGS

static int fails;
#define EXPECT(cond) do { if (!(cond)) { printf("a32_thunks: %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
    uint64_t x[9];
    uint8_t v[8 * 16];
    const uint32_t s[8] = { 0x3f800000u, 0x40000000u };
    // BindUniformBuffer(cmdbuf, stage, index, NVNbufferAddress, size): r0 r1 r2, r3 skipped, [sp] dword, [sp+8] word
    {
        const uint32_t r[4] = { 0x1000, 4, 7, 0xdead };
        const uint32_t stk[4] = { 0x89abcdefu, 0x01234567u, 0x100, 0 };
        const char *cls = gfxhost_a32_class("nvnCommandBufferBindUniformBuffer");
        EXPECT(cls && !strcmp(cls, "pwwDw"));
        gfxhost_a32_args(cls, r, stk, s, x, v);
        EXPECT(x[0] == 0x1000 && x[1] == 4 && x[2] == 7);
        EXPECT(x[3] == 0x0123456789abcdefull && x[4] == 0x100);
    }
    // BindVertexBuffer(cmdbuf, index, NVNbufferAddress, size): r0 r1, r2:r3, [sp]
    {
        const uint32_t r[4] = { 0x1000, 2, 0x11111111u, 0x22 };
        const uint32_t stk[2] = { 0x40, 0 };
        gfxhost_a32_args(gfxhost_a32_class("nvnCommandBufferBindVertexBuffer"), r, stk, s, x, v);
        EXPECT(x[2] == 0x2211111111ull && x[3] == 0x40);
    }
    // a signed word (ptrdiff_t) sign-extends; registers past the class string are copied as words
    {
        const uint32_t r[4] = { 0x1000, 0x2000, 0xfffffff0u, 0x30 };
        gfxhost_a32_args(gfxhost_a32_class("nvnBufferBuilderSetStorage"), r, NULL, s, x, v);
        EXPECT(x[2] == (uint64_t)-16 && x[3] == 0x30);
        gfxhost_a32_args("p", r, NULL, s, x, v);
        EXPECT(x[0] == 0x1000 && x[1] == 0x2000 && x[2] == 0xfffffff0u && x[3] == 0x30 && x[4] == 0);
    }
    // floats: s0..s7 into the low lanes of v0..v7; a 64-bit result splits over r0 / r1
    {
        float f;
        memcpy(&f, v + 16, 4);
        EXPECT(f == 2.0f);
        uint32_t rr[2], s0;
        x[0] = 0x0000000500000006ull;
        gfxhost_a32_result(x, v, rr, &s0);
        EXPECT(rr[0] == 6 && rr[1] == 5 && s0 == 0x3f800000u);
    }
    // every class has only known letters, and no entry point needs more than x0..x8
    for (unsigned i = 0; i < GFXHOST_A32_NSIGS; i++) {
        EXPECT(strspn(gfxhost_a32_sigs[i].cls, "pwsD") == strlen(gfxhost_a32_sigs[i].cls));
        EXPECT(strlen(gfxhost_a32_sigs[i].cls) <= 9);
        if (i) EXPECT(strcmp(gfxhost_a32_sigs[i - 1].name, gfxhost_a32_sigs[i].name) < 0);
    }
    if (!fails) printf("a32_thunks: %u entry points, marshalling ok\n", GFXHOST_A32_NSIGS);
    return fails != 0;
}
