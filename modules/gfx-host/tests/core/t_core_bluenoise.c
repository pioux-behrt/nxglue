// tests/core/t_core_bluenoise.c: the blue noise of NXGLUE_DITHER (src/nvn/vulkan/bluenoise64.inc, Christoph Peters'
// LDR_LLL1_0.png, CC0; third_party/bluenoise/PROVENANCE) is intact: 64 x 64 bytes, every level 0..255 exactly 16 times
// (so the dither is centred: mean 127.5), and blue (neighbours differ more than white noise's 85.3 on average, both axes,
// wrapping as the shaders tile it). No GPU.
#include <stdio.h>
#include <stdlib.h>
#include "../../src/nvn/vulkan/bluenoise64.inc"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void) {
    CHECK(sizeof gfxhost_bluenoise64 == 4096);
    int hist[256] = {0};
    for (int i = 0; i < 4096; i++) hist[gfxhost_bluenoise64[i]]++;
    int flat = 1;
    for (int k = 0; k < 256; k++) flat &= hist[k] == 16;
    CHECK(flat);
    long dh = 0, dv = 0;
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            int a = gfxhost_bluenoise64[y * 64 + x];
            dh += abs(a - gfxhost_bluenoise64[y * 64 + (x + 1) % 64]);
            dv += abs(a - gfxhost_bluenoise64[((y + 1) % 64) * 64 + x]);
        }
    CHECK(dh > 95 * 4096L && dv > 95 * 4096L);   // (the table: 99.4 / 99.3)
    if (fails) return 1;
    printf("PASS bluenoise: 4096 bytes, 256 levels x 16, mean neighbour step %.1f / %.1f\n", dh / 4096.0, dv / 4096.0);
    return 0;
}
