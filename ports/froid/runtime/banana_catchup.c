// froid catch-up (owner 12-02 "game speed right below 60 fps") on the library driver (nxglue_rt_hooks.h
// nxrt_catchup_install, game_clock mode). The game keeps its own clock: its frame update, CGameArchitectureSupport::
// Update(), adds the wall time since the last frame to an accumulator and runs whole 1/60 s ticks until the debt is
// paid, at least one per frame; it forgets the debt when one frame took longer than a limit the object holds (a float at
// +0xa4, 0.02 s from its constructor) and then runs one tick: below 50 fps the game slows down. Its caller also
// re-stamps the "last frame" tick (+0x20) with GetSystemTick() right before the call, so the body measures ~0 and runs
// exactly one tick per frame at any rate. game_clock hands the body the stamp the body itself left at the end of the
// previous call and sets the limit to the library's max_steps ticks: at 30 fps the game's own loop runs 2 ticks, at 20
// fps 3; a longer frame (a load, a hitch) still runs one tick with no burst after. No tick is the library's: the game's
// own accumulator decides. Knob, off conditions and the [catchup] line are the library's (BANANA_CATCHUP).
// CGameArchitectureSupport::Update is a direct call: its body is kept (runtime/hle_symbols.txt + runtime/hle_keep.txt)
// and the tick is the catchup_tick row of runtime/hooks.tsv. The code words game_clock relies on are checked once against the
// main in memory; a mismatch logs and leaves the game's own clock alone.
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "hle.h"
#include "banana.h"

uint64_t loader_find_symbol(const char *name);

#define SYM_UPDATE "_ZN24CGameArchitectureSupport6UpdateEv"
#define ARCH_STAMP 0x20   // u64: system tick of the last frame (the caller re-stamps it just before the call)
#define ARCH_TICKS 0x94   // u32: ticks run (the game's own counter, +1 per tick)
#define ARCH_LIMIT 0xa4   // float: the longest frame (s) whose time is paid back in ticks; 0.02 from the constructor
#define TICK_S (1.0f / 60.0f)

// the words of CGameArchitectureSupport::Update this relies on (offsets from its start; main build f48bd40d89b529c1)
static const struct { uint32_t off, word; } k_words[] = {
    {0x20, 0xf9401268},   // ldr  x8, [x19, #0x20]      the last frame's stamp (frame time = now - stamp)
    {0x68, 0xf9001260},   // str  x0, [x19, #0x20]      this frame's stamp (its second GetSystemTick)
    {0x60, 0xbd40a660},   // ldr  s0, [x19, #0xa4]      the limit
    {0x64, 0x1e202100},   // fcmp s8, s0                this frame's time vs the limit
    {0x6c, 0x5400008d},   // b.le                       (within: keep the debt)
    {0x70, 0x52a79108},   // mov  w8, #0x3c880000       (over: the debt = one tick, 1/60)
    {0x74, 0x72911128},   // movk w8, #0x8889
    {0x178, 0xb9409668},  // ldr  w8, [x19, #0x94]      the tick counter
    {0x184, 0xb9009668},  // str  w8, [x19, #0x94]
};

static int g_state;                 // 0 = not checked, 1 = the words match, -1 = they differ (the game's own clock)
static uint64_t g_self, g_stamp;    // the object and the stamp its body left at the end of the last call

static void check(uint64_t body) {
    g_state = -1;
    if (!body) { LOG("[catchup] %s not found: the game's own clock\n", SYM_UPDATE); return; }
    for (size_t i = 0; i < sizeof k_words / sizeof k_words[0]; i++) {
        uint32_t w;
        memcpy(&w, (const void *)(uintptr_t)(body + k_words[i].off), 4);
        if (w != k_words[i].word) {
            LOG("[catchup] CGameArchitectureSupport::Update +0x%x reads %08x, not %08x (another build?): the game's own clock\n",
                k_words[i].off, w, k_words[i].word);
            return;
        }
    }
    g_state = 1;
}

// the library's tick: max_steps = the ticks the game may run this loop (1: catch-up off, inactive or refused)
uint32_t banana_game_clock(void *cpu, uint32_t max_steps, void (*body)(void *cpu)) {   // (NxgluePort.catchup)
    Cpu *c = cpu;
    uint64_t self = c->x[0];
    if (!g_state) check(loader_find_symbol(SYM_UPDATE));
    if (!self || g_state < 0) { body(c); return 1; }
    uint64_t *stamp = (uint64_t *)(uintptr_t)(self + ARCH_STAMP);
    volatile uint32_t *ticks = (volatile uint32_t *)(uintptr_t)(self + ARCH_TICKS);
    // the limit: max_steps ticks, or the constructor's 0.02 s while there is nothing to pay back
    *(float *)(uintptr_t)(self + ARCH_LIMIT) = max_steps > 1 ? (float)max_steps * TICK_S + 0.001f : 0.02f;
    // the caller just re-stamped +0x20 with now: with steps to pay, put back the stamp of the last update so the body
    // measures the wall time since then (a new object, or a stamp not older than the caller's, is left alone)
    if (max_steps > 1 && self == g_self && g_stamp && g_stamp <= *stamp) *stamp = g_stamp;
    uint32_t k = *ticks;
    body(c);
    g_self = self, g_stamp = *stamp;
    return *ticks - k;
}
