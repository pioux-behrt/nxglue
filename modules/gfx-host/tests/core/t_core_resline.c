// The lines the menu shows beside a render scale choice (output_scale_mode_lines): made-up window sizes; no GPU.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include "output_scale.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void) {
    OutScale o;
    CHECK(output_scale_mode_lines(0) == 0 && output_scale_mode_lines(2) == 0);   // (no frame yet: the plain labels)
    output_scale(2560, 1440, true, 1.0, 0, 0, &o);
    CHECK(output_scale_mode_lines(0) == 1440 && output_scale_mode_lines(10) == 1080 && output_scale_mode_lines(12) == 720);
    CHECK(output_scale_mode_lines(11) == 360 && output_scale_mode_lines(2) == 2160 && output_scale_mode_lines(4) == 4320);
    CHECK(output_scale_mode_lines(9) == 0);                                       // (Dynamic: none)
    output_scale(1920, 1080, true, 2.0, 0, 0, &o);
    CHECK(output_scale_mode_lines(0) == 1080 && output_scale_mode_lines(10) == 810 && output_scale_mode_lines(12) == 540);
    CHECK(output_scale_mode_lines(11) == 270 && output_scale_mode_lines(3) == 3240);
    output_scale(1366, 768, true, 3.0, 0, 0, &o);
    CHECK(output_scale_mode_lines(0) == 768 && output_scale_mode_lines(10) == 576 && output_scale_mode_lines(11) == 192);
    if (!fails) printf("PASS: render scale lines - Match display, 75 / 50 / 25%%, 2x..4x from the last window; none before a frame and for Dynamic\n");
    return fails != 0;
}
