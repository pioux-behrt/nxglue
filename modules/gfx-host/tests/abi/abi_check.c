// tests/abi: compile the draft target API (include/gfxhost_next.h, gfxhost_vulkan.h, gfxhost_util.h, gfxhost_testing.h) as C11 and as C++17 with
// -Wall -Wextra -Wpedantic -Werror, and pin struct layouts (ABI rule 4). Built by `make abi-check`;
// nothing is linked or run. LP64 (x86_64, aarch64) and ILP32 (armv7 hard-float) layouts are generated files; a
// change there is an ABI change and needs NXGLUE_ABI (a real break) or GFXHOST_PLUGIN_ABI bumped.
#include "gfxhost_next.h"
#include "gfxhost_entry.h"   // (HOST_ABI 25: includable next to gfxhost_next.h)
#include "gfxhost_vulkan.h"
#include "gfxhost_util.h"
#define GFXHOST_TESTING 1
#include "gfxhost_testing.h"

#ifdef __cplusplus
#  define SA(c, m) static_assert(c, m)
#else
#  define SA(c, m) _Static_assert(c, m)
#endif

// Every field of every public struct, from clang's record layouts (tools/gen_abi_layout.py, `make abi-layout`).
#if UINTPTR_MAX == 0xffffffffffffffffu
#  include "layout_lp64.h"
#elif UINTPTR_MAX == 0xffffffffu
#  include "layout_ilp32.h"
#else
#  error "no layout file for this pointer size"
#endif

// size first, everywhere (rule 3); lane contexts carry no instance pointer (N1: no field named inst)
SA(offsetof(GfxhostConfig, size) == 0, "size first");
SA(offsetof(GfxhostPlugin, size) == 0, "size first");
SA(offsetof(GfxhostShaderRule, size) == 0, "size first");
SA(offsetof(GfxhostInlineCtx, size) == 0, "size first");
SA(offsetof(GfxhostWorkerCtx, size) == 0, "size first");

SA(sizeof(GfxhostTicket) == 8, "tickets are 64-bit");
SA(sizeof(GfxhostResult) == 4, "results are uint32_t");
SA(GFXHOST_TICKET_UNKNOWN != 0 && GFXHOST_TICKET_NONE == 0, "ticket value 0 and the UNKNOWN state are distinct (r3 R7)");
SA(GFXHOST_PENDING < 0x100u && GFXHOST_FROZEN < 0x100u && GFXHOST_E_INVALID >= 0x100u, "success below 0x100");

// A do-nothing plugin: each callback has its lane's context type. Putting a worker-lane function in an inline
// slot is a compile error (tests/abi/lane_mismatch.c must fail to build).
static uint32_t noop_draw(GfxhostInlineCtx *c, const GfxhostDraw *d, GfxhostDrawEdit *e) {
    (void)c; (void)d; (void)e;
    return 0;
}
static void noop_shader(GfxhostWorkerCtx *c, const GfxhostShaderInfo *s, GfxhostShaderEdit *e) {
    (void)c; (void)s; (void)e;
}
static uint32_t pass_enabled(GfxhostInlineCtx *c, const GfxhostFrameInfo *fi) {
    (void)c; (void)fi;
    return 1;
}

void gfxhost_abi_check_fill(GfxhostPlugin *p, GfxhostPassDesc *pass, GfxhostConfig *cfg);
void gfxhost_abi_check_fill(GfxhostPlugin *p, GfxhostPassDesc *pass, GfxhostConfig *cfg) {
    pass->size = (uint32_t)sizeof *pass;
    pass->when = GFXHOST_AT_BEFORE_PRESENT;
    pass->name = "abi-check";
    pass->enabled = pass_enabled;
    p->size = (uint32_t)sizeof *p;
    p->abi = GFXHOST_PLUGIN_ABI;
    p->name = "abi-check";
    p->interest = GFXHOST_WANT_DRAW | GFXHOST_WANT_SHADER;
    p->on_draw = noop_draw;
    p->on_shader = noop_shader;
    p->passes = pass;
    p->pass_count = 1;
    p->hash_version = GFXHOST_HASH_V1;
    cfg->size = (uint32_t)sizeof *cfg;
    cfg->host_abi = NXGLUE_ABI;
    cfg->plugin_count = 1;
}
