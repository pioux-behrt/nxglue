// binders/tests: a stand-in game code library unit for t_hooks_keep (built -fPIC -shared -fvisibility=hidden like a
// port's gamelib): one kept body by NXRT_HOOK_KEEP, and an exported "game code" that calls it directly.
// SPDX-License-Identifier: MIT
#include "gamelib.h"
#include "nxglue_rt_hooks.h"

static int g_body;
void hle__ZN4Game6updateEv__lifted(Cpu *c) { (void)c; g_body++; }   // (glgen --hle-keep: the game's body)
NXRT_HOOK_KEEP(_ZN4Game6updateEv)

// (game code: a direct bl to the kept function, then how often its body ran)
GAMELIB_EXPORT int t_keep_game_code(Cpu *c) {
    hle__ZN4Game6updateEv(c);
    return g_body;
}
