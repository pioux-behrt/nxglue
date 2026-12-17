// White-box test of guest calls from inside an NVN call (CONTRACTS §1.9 r20, src/nvn/host.h gfxhost__call_guest): a
// port whose call_guest runs the guest on the very register file the proc's GfxhostArgs view points at, and whose
// guest code clobbers every caller-saved register (x0-x17, v0-v31; as the game's command memory callback may, being
// an AAPCS64 callee). A recording proc whose record does not fit calls the memory callback; the callback adds command
// memory (a nested NVN call on the same registers). After the proc the view's x0-x8 / v0-v7 are what the port passed,
// and the record is byte for byte the one the same call makes without a callback.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "nvnscript.h"

// the port's register file for the one guest thread (GfxhostArgs.guest_ctx)
typedef struct Regs { uint64_t x[32]; uint8_t v[32 * 16]; } Regs;
static Regs g_regs;
static struct {
    GfxhostInstance *inst;
    GfxhostProc add_mem;
    uint64_t cb, data, fn, pool, off, len;
    int calls, bad;
} g_cg;

static void clobber(void) {
    for (int i = 0; i < 18; i++) g_regs.x[i] = 0xBAD0000000000000ull | (uint64_t)i;
    memset(g_regs.v, 0xA5, sizeof g_regs.v);
}
static GfxhostArgs view(void) {
    GfxhostArgs a;
    memset(&a, 0, sizeof a);
    a.size = (uint32_t)sizeof a, a.x = g_regs.x, a.v = g_regs.v, a.guest_ctx = &g_regs, a.inst = g_cg.inst;
    return a;
}
// the port's call_guest and the game's callback in one: args into x0..x3, the callee clobbers, then calls
// nvnCommandBufferAddCommandMemory(cmdbuf, pool, offset, size) through the same registers, and clobbers again
static uint64_t fake_call_guest(void *hc, void *gc, uint64_t addr, const uint64_t *args, uint32_t n) {
    (void)hc;
    g_cg.calls++;
    if (gc != &g_regs || addr != g_cg.fn || n != 4 || args[0] != g_cg.cb || args[1] != 0 || args[3] != g_cg.data) g_cg.bad++;
    for (uint32_t i = 0; i < n; i++) g_regs.x[i] = args[i];
    clobber();
    g_regs.x[0] = g_cg.cb, g_regs.x[1] = g_cg.pool, g_regs.x[2] = g_cg.off, g_regs.x[3] = g_cg.len;
    GfxhostArgs a = view();
    g_cg.add_mem(&a);
    clobber();
    g_regs.x[0] = 0;
    return 0;
}

static const char g_setup[] =
    "$cb = obj NVNcommandBuffer\nexpect call nvnCommandBufferInitialize $cb $dev == 1\n"
    "call nvnCommandBufferAddCommandMemory $cb $pool 0x20000 0xC0\n"       // the barrier fits, nothing after it
    "call nvnCommandBufferSetMemoryCallback $cb 0x7100001000\n"
    "call nvnCommandBufferSetMemoryCallbackData $cb 0x5EED\n"
    "call nvnCommandBufferBeginRecording $cb\n"
    "$ref = obj NVNcommandBuffer\nexpect call nvnCommandBufferInitialize $ref $dev == 1\n"
    "call nvnCommandBufferAddCommandMemory $ref $pool 0x38000 0x1000\n"    // the same call with room: no callback
    "call nvnCommandBufferBeginRecording $ref\n";

// the port's registers for nvnCommandBufferSetDepthRange(cmdbuf, 0.25, 0.75): every other register has a value too
static void fill(uint64_t cmdbuf) {
    for (int i = 0; i < 32; i++) g_regs.x[i] = 0x1000 + (uint64_t)i;
    for (int i = 0; i < 32 * 16; i++) g_regs.v[i] = (uint8_t)(i * 7 + 1);
    float f[2] = {0.25f, 0.75f};
    memcpy(g_regs.v, &f[0], 4), memcpy(g_regs.v + 16, &f[1], 4);
    g_regs.x[0] = cmdbuf;
}

static void t_lib_callguest_args_survive(void) {
    B2Env e;
    GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    e.host.call_guest = fake_call_guest;
    NvsScript *s = nvs_frames_start(&e);
    g_cg.inst = s->inst;
    CHECKF(nvs_run(s, g_setup, sizeof g_setup - 1) == GFXHOST_OK, "setup: %s", nvs_error(s));
    g_cg.cb = nvs_var(s, "$cb"), g_cg.pool = nvs_var(s, "$pool"), g_cg.fn = 0x7100001000ull, g_cg.data = 0x5EED;
    g_cg.off = 0x30000, g_cg.len = 0x1000;
    g_cg.add_mem = gfxhost_proc(s->inst, "nvnCommandBufferAddCommandMemory");
    GfxhostProc depth = gfxhost_proc(s->inst, "nvnCommandBufferSetDepthRange");
    CHECK(g_cg.add_mem && depth);
    uint64_t poolmem = nvs_var(s, "$poolmem");

    // the reference: the same call into a buffer with room
    fill(nvs_var(s, "$ref"));
    GfxhostArgs a = view();
    depth(&a);
    EXPECT_EQ(g_cg.calls, 0);
    const uint8_t *ref_rec = (const uint8_t *)(uintptr_t)(poolmem + 0x38000 + 80);   // (after the barrier record)

    // the call that does not fit: one callback, which clobbers the registers the view points at
    fill(g_cg.cb);
    Regs before = g_regs;
    a = view();
    depth(&a);
    EXPECT_EQ(g_cg.calls, 1);
    EXPECT_EQ(g_cg.bad, 0);
    EXPECT(memcmp(g_regs.x, before.x, 9 * sizeof g_regs.x[0]) == 0);   // x0-x8 as the port passed them
    EXPECT(memcmp(g_regs.v, before.v, 8 * 16) == 0);                    // v0-v7 too
    for (int i = 0; i < 9; i++)
        if (g_regs.x[i] != before.x[i]) printf("    x%d = 0x%llx, was 0x%llx\n", i, (unsigned long long)g_regs.x[i],
                                                (unsigned long long)before.x[i]);
    // the record went to the callback's memory, the same bytes as the reference (header, x1..x7, s0..s3, the range)
    const uint8_t *rec = (const uint8_t *)(uintptr_t)(poolmem + 0x30000);
    uint32_t op, size, jop;
    memcpy(&op, rec, 4), memcpy(&size, rec + 4, 4);
    EXPECT(op != 0 && size == 88);
    EXPECT(memcmp(rec, ref_rec, 88) == 0);
    float range[2];
    memcpy(range, rec + 80, 8);
    EXPECT(range[0] == 0.25f && range[1] == 0.75f);
    // and the first chunk ends in a jump to it
    const uint8_t *old = (const uint8_t *)(uintptr_t)(poolmem + 0x20000 + 80);
    uint64_t to;
    memcpy(&jop, old, 4), memcpy(&to, old + 8, 8);
    EXPECT(jop == 1 && to == poolmem + 0x30000);
    nvs_close(s);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_callguest_args_survive, "CONTRACTS §1.9 r20 guest calls from inside an NVN call; "),
};
TH_MAIN(cases)
