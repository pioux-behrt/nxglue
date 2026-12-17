// tests/sdl/t_keynames.c: input-host's key names (src/core/names.c, written from SDL3's naming) against SDL3's own
// scancode names, for every usage (SDL scancodes are the USB usage numbers). Lives with the SDL3 tests because it
// links libSDL3; the library itself never does (make seam-check). Pins what bind_key_* ini lines say, which v0.2.1 ports
// wrote with SDL_GetScancodeName and input-host writes with inputhost_key_name.
// SPDX-License-Identifier: MIT
#include "../th.h"

#include <SDL3/SDL.h>

#include "inputhost.h"

static void t_keynames_equal_sdl(void) {   // every name input-host has is SDL's, both ways
    int named = 0;
    for (int u = 1; u < INPUTHOST_KEY_COUNT; u++) {
        const char *n = inputhost_key_name(u);
        if (!n) continue;
        named++;
        const char *s = SDL_GetScancodeName((SDL_Scancode)u);
        EXPECT_STR(n, s);
        // (SDL names two usages "Return" (40, 158): the name reads back as the first one in both libraries)
        EXPECT_EQ(inputhost_key_from_name(n), (int)SDL_GetScancodeFromName(n));
        if (u <= 101 || u >= 224) EXPECT_EQ(inputhost_key_from_name(n), u);   // (every key a default binding uses)
    }
    printf("    %d usages named\n", named);
    CHECK(named > 100);
}
static void t_keynames_cover_sdl(void) {   // every key SDL names (keyboard page 4..231) is named by input-host too
    int missing = 0;
    for (int u = 4; u <= 231; u++) {
        const char *s = SDL_GetScancodeName((SDL_Scancode)u);
        if (!s || !*s || inputhost_key_name(u)) continue;
        if (missing++ < 12) printf("    usage %d: SDL \"%s\", input-host none\n", u, s);
    }
    CHECKF(missing == 0, "%d usage(s) SDL names that input-host does not (a bind_key_* line a v0.2.1 ini could hold)", missing);
}

static th_case cases[] = {
    TH_CASE(t_keynames_equal_sdl, "1.3 keys"),
    TH_CASE(t_keynames_cover_sdl, "1.3 keys"),
};
int main(int argc, char **argv) { return th_main(argc, argv, cases, sizeof cases / sizeof *cases, __FILE__); }
