// Stand-ins for what nxglue_rt_hooks.h's catch-up driver reads (t_hooks.c, t_hooks32.c): the port entry's knob lookup
// and instances, gfx-host's present interval and catch-up answer, input-host's pad mask, sys-host's clock (a fake
// clock the test moves). SPDX-License-Identifier: MIT
#pragma once
static uint64_t g_now = 1000000000ull;      // the fake clock
static const char *g_knob;                  // <P>_CATCHUP
static bool g_allowed = true;               // gfxhost_catchup_allowed's answer
static int g_allowed_calls;
static uint32_t g_iv = 1;                   // the game's present interval
static int g_masked;                        // the pad is masked
static struct GfxhostInstance *g_gi = (struct GfxhostInstance *)(uintptr_t)0x1000;
static struct InputhostInstance *g_ih = (struct InputhostInstance *)(uintptr_t)0x2000;
uint64_t syshost_plat_now_ns(void) { return g_now; }
const char *nxglue_port_env(const char *suffix) { return !strcmp(suffix, "CATCHUP") ? g_knob : NULL; }
struct GfxhostInstance *nxglue_port_gfxhost(void) { return g_gi; }
struct InputhostInstance *nxglue_port_inputhost(void) { return g_ih; }
bool gfxhost_catchup_allowed(struct GfxhostInstance *inst) { g_allowed_calls += inst == g_gi; return g_allowed; }
uint32_t gfxhost_game_present_interval(struct GfxhostInstance *inst) { return inst == g_gi ? g_iv : 0; }
int inputhost_pad_masked(InputhostInstance *ih) { return ih == g_ih ? g_masked : 0; }
