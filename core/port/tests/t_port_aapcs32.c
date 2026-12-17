// core/port: the AAPCS32 widening of an SDK row's arguments (nxglue_port_aapcs32.h). SPDX-License-Identifier: MIT
#include <stdio.h>
#include "nxglue_port_aapcs32.h"

static int fails;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); fails++; } } while (0)

int main(void) {
    const uint32_t r[4] = {0x11111111u, 0xfffffffeu, 0x33333333u, 0x80000000u};
    const uint32_t stk[6] = {0x55555555u, 0x66666666u, 0x77777777u, 0x88888888u, 0x99999999u, 0xaaaaaaaau};
    uint64_t a[16];
    // words: pointers zero-extend, 32-bit integers sign-extend
    CHECK(nxglue_port_aapcs32_widen("pip>i", r, stk, a, 16) == 3);
    CHECK(a[0] == 0x11111111u && a[1] == 0xfffffffffffffffeull && a[2] == 0x33333333u);
    CHECK(nxglue_port_aapcs32_widen("pipi>i", r, stk, a, 16) == 4 && a[3] == 0xffffffff80000000ull);
    // past r3: the stack, 4-byte slots
    CHECK(nxglue_port_aapcs32_widen("pppppp", r, stk, a, 16) == 6 && a[3] == 0x80000000u && a[4] == 0x55555555u &&
          a[5] == 0x66666666u);
    // a 64-bit argument: an even register pair (r1 is skipped after one word)
    CHECK(nxglue_port_aapcs32_widen("pl", r, stk, a, 16) == 2 && a[0] == 0x11111111u && a[1] == 0x8000000033333333ull);
    CHECK(nxglue_port_aapcs32_widen("lp", r, stk, a, 16) == 2 && a[0] == 0xfffffffe11111111ull && a[1] == 0x33333333u);
    // no pair left in r2-r3 after three words: the stack, 8-aligned, and later words stay on the stack (r3 unused)
    CHECK(nxglue_port_aapcs32_widen("pppli", r, stk, a, 16) == 5 && a[3] == 0x6666666655555555ull && a[4] == 0x77777777u);
    CHECK(nxglue_port_aapcs32_widen("ppppil", r, stk, a, 16) == 6 && a[4] == 0x55555555u && a[5] == 0x8888888877777777ull);
    // no arguments; the result letter is not an argument
    CHECK(nxglue_port_aapcs32_widen(">i", r, stk, a, 16) == 0 && nxglue_port_aapcs32_widen("", r, stk, a, 16) == 0);
    // refused: floats, 128-bit values, unnormalised letters, too many
    CHECK(nxglue_port_aapcs32_widen("pf", r, stk, a, 16) == -1 && nxglue_port_aapcs32_widen("d", r, stk, a, 16) == -1);
    CHECK(nxglue_port_aapcs32_widen("L", r, stk, a, 16) == -1 && nxglue_port_aapcs32_widen("tp", r, stk, a, 16) == -1);
    CHECK(nxglue_port_aapcs32_widen("ppp", r, stk, a, 2) == -1);
    printf("t_port_aapcs32: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
