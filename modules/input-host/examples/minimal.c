// SPDX-License-Identifier: MIT
// examples/minimal.c: input-host used alone (no gfx-host, no sys-host, no core/rt, no SDL). Link libinputhost.a.
// The core is console-neutral and has no device back end of its own: a port adds one (libinputhost_sdl.a, the SDL3
// back end, or its own through inputhost_backend.h). Per frame the port calls inputhost_frame, then reads
// inputhost_player_state(player) from whatever thread asks the game's "pad state" question.
// This program has no back end and no game: one player slot, no device, a neutral state.
#include <stdio.h>
#include <string.h>
#include "inputhost.h"

int main(void) {
    InputhostHost h;
    memset(&h, 0, sizeof h);
    h.size = (uint32_t)sizeof h; h.abi = NXGLUE_ABI;   // every callback optional: NULL = the default
    InputhostConfig c;
    memset(&c, 0, sizeof c);
    c.size = (uint32_t)sizeof c; c.abi = NXGLUE_ABI; c.host = &h; c.max_players = 1;
    InputhostInstance *ih = NULL;
    InputhostErr e = inputhost_create(&c, &ih);
    if (e != INPUTHOST_OK || !ih) { fprintf(stderr, "example: inputhost_create failed (%d)\n", (int)e); return 1; }
    printf("example: %s\n", inputhost_version_string());
    inputhost_frame(ih, 1);
    InputhostPlayerState s;
    memset(&s, 0, sizeof s);
    s.size = (uint32_t)sizeof s;
    e = inputhost_player_state(ih, 0, &s);
    printf("example: player 0 connected=%u buttons=0x%x (err %d)\n", s.connected, s.buttons, (int)e);
    inputhost_destroy(ih);
    return 0;
}
