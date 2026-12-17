// SPDX-License-Identifier: MIT
// gfx-host: the library's version string (CONTRACTS §1.1). GFXHOST__BUILD_ID comes from tools/build_id.sh at build
// time (the Makefile passes it to this file only, so a new commit rebuilds one object).
#include "api.h"

#ifndef GFXHOST__BUILD_ID
#define GFXHOST__BUILD_ID "unknown"
#endif

const char *gfxhost_version_string(void) { return GFXHOST__BUILD_ID; }

// The build id as an ELF note: core/rt names it in the run-ident line, read from the running process.
#if defined(__ELF__)
#include <stdint.h>
#define GFXHOST__ID_NOTE "gfx-host=" GFXHOST__BUILD_ID
__attribute__((section(".note.nxglue"), used, aligned(4))) static const struct {
    uint32_t namesz, descsz, type; char name[8]; char desc[(sizeof GFXHOST__ID_NOTE + 3) & ~3u];
} gfxhost__id_note = {7, sizeof GFXHOST__ID_NOTE, 1, "nxglue", GFXHOST__ID_NOTE};
#endif
