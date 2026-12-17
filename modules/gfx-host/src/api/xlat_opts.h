// gfx-host internal: the translator's options in the B2 library, shared by xlat.c and
// xlat_host.c (which answers the translator's GFXHOST_* lookups from them). Plain C, no library types.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

typedef struct GfxhostXlatOpts {
    bool set;          // fixed for the process at the first translation (the translator caches its options)
    bool structured;   // static stacks + structured control flow (GFXHOST_SHADER_STRUCTURE)
    bool push;         // c1 inlined + constant-buffer push constants (GFXHOST_SHADER_PUSH)
    bool cb_vec4;      // constant-buffer reads grouped as vec4 (NXGLUE_DEBUG_FEATURE=cb_vec4)
    unsigned char cb_rows;      // aligned register-offset constant-buffer reads as whole rows (NXGLUE_DEBUG_FEATURE=cb_rows)
    bool stack_vars;   // the branch stacks as named variables (Intel), else arrays
    bool quad_deriv;   // fragment quad shuffles through derivatives (NXGLUE_DEBUG_FEATURE=quad_deriv: no fragment subgroup shuffles)
    unsigned char gather_bits; // gathers + half a subtexel at this many subtexel bits (NXGLUE_DEBUG_FEATURE=gather_nudge); 0: off
    bool opt_fs;       // fragment / compute SPIR-V through the optimiser (GFXHOST_SHADER_OPT_FS)
    bool gmem_base;    // (D53) global memory by the sparse windows' base addresses (GFXHOST_GUEST_LAYOUT=sparse), else
                       // the translator's own form (the chunk table's: one buffer until M1b sets the table up)
} GfxhostXlatOpts;
extern GfxhostXlatOpts gfxhost__xlat_opts;
