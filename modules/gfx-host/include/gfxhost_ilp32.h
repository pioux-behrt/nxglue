// gfx-host: ILP32 (AArch32) guests. Usable with either API header (include/gfxhost.h, stage A, which is frozen;
// include/gfxhost_next.h, which includes this one).
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif


// GfxhostHostInit with flags after its fields: a port passes one to gfxhost_create as a const GfxhostHostInit *
// with size = sizeof(GfxhostHostInitEx); a library that predates it reads the first three fields only.
struct GfxhostGuestRegion;
typedef struct GfxhostHostInitEx {
    uint32_t size;
    uint32_t region_count;
    const struct GfxhostGuestRegion *regions;                 // copied
    uint32_t flags;                                           // GFXHOST_INIT_*
} GfxhostHostInitEx;
// The guest is ILP32 (AArch32): pointers in guest memory (the arrays and structs NVN calls take) are 32 bits wide.
// Its NVN calls still arrive as an AAPCS64-shaped view: the port widens the AAPCS32 registers into it by the a32
// classes of tests/data/nvn_signatures.tsv (tools/gen_a32_thunks.py).
#define GFXHOST_INIT_GUEST_ILP32   (1u << 0)

#ifdef __cplusplus
}
#endif
