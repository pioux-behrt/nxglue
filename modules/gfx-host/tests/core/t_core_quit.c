// SPDX-License-Identifier: MIT
// gfxhost_quit (r47): a plain pass-through to backend_quit, any instance (also NULL), callable repeatedly.
#include <stdio.h>
#include "gfxhost_next.h"

static int g_calls;
void backend_quit(void) { g_calls++; }   // (the Vulkan one is idempotent itself, device.c)

int main(void) {
    int fails = 0;
    gfxhost_quit(NULL);
    if (g_calls != 1) { printf("FAIL first call: %d\n", g_calls); fails++; }
    gfxhost_quit(NULL);
    if (g_calls != 2) { printf("FAIL second call: %d\n", g_calls); fails++; }
    printf(fails ? "FAIL\n" : "PASS t_core_quit\n");
    return fails != 0;
}
