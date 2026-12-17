// Empty entry-point and reset tables, for tests that link host.c without the core (make test-core, tests/core).
// Such a tool is its own port: the translator's <P>_VK_* knobs come from its environment (the core's host
// defaults have no settings).
#include <stdlib.h>
#include "../src/nvn/nxglue_debug.h"

#include "gfxhost.h"
typedef struct { const char *name; GfxhostProc fn; } GfxhostProcEntry;
const GfxhostProcEntry gfxhost__procs[] = {{0, 0}};
const uint32_t gfxhost__n_procs = 0;
void (*const gfxhost__resets[])(void) = {0};
const uint32_t gfxhost__n_resets = 0;

extern GfxhostHost gfxhost__host;   // (src/nvn/host.c)
static const char *tool_setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
__attribute__((constructor)) static void tool_settings(void) { gfxhost__host.setting = tool_setting; }
// (src/capture/capture.c: such a tool records nothing)
GfxhostProc gfxhost__cap_wrap(uint32_t index, GfxhostProc fn) { (void)index; return fn; }
// (src/nvn/vulkan/ext_present.c, HOST_ABI 44: menu.c asks it; such a tool has no outside renderer)
#include <stdbool.h>
bool gfxhost__ext_enabled(void) { return false; }
