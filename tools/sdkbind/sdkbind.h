// tools/sdkbind: the SDK bind plan of a port's build (README.md). SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nx_sdk_row.h"

#define SDKBIND_VERSION "0.1"

typedef struct SbSym { const char *name; uint64_t value, size; } SbSym;   // a defined exported function
typedef struct SbModule {
    char name[32];
    uint64_t base, size, text_lo, text_hi;
    uint8_t *image;
    SbSym *syms;
    uint64_t nsyms;
    char build_id[72];       // hex, trailing zero bytes dropped (as guest-lifter prints it)
    char sdk_version[64];    // "NintendoSdk_nnSdk-X_Y_Z..." or ""
} SbModule;

int sb_nso_read(const char *path, const char *name, uint64_t base, SbModule *m, char *why, size_t why_size);
void sb_nso_free(SbModule *m);
long sb_lz4_decode(const uint8_t *src, size_t n, uint8_t *dst, size_t cap);

// The libraries whose tables sdkbind reads (tables.c; tests link a fake one). Any number: sys-host now, audio-host
// and the others when they have rows.
typedef struct SdkbindLib {
    const char *name;
    const NxSdkRow *(*rows)(uint32_t *count);
    const NxSdkFamily *(*families)(uint32_t *count);
} SdkbindLib;
extern const SdkbindLib sdkbind_libs[];
extern const uint32_t sdkbind_nlibs;

uint64_t sb_hash(const char *s);   // FNV-1a 64 (= core/rt nxrt_sdk_hash)
// The thunk of one row (A64): writes the C function hle_<sanitized>(Cpu *) calling slot `slot`; 0, or -1 with why
// when the sig cannot be passed in registers.
// nodiff: a dual build's thunk never runs the row in the mode-F harness (L2 rows: state shared with other threads and
// the kernel; SDKDIFF on them runs the row alone, like no SDKDIFF).
int sb_thunk(char *out, size_t cap, const char *mangled, const char *sig, uint32_t slot, int keep, int nodiff, char *why, size_t why_size);
// L2: the row's variants string ("<variant>:<build id>[,<build id>...]") lists this module's build id.
int sb_variant_ok(const char *variants, const char *build_id);
void sb_sanitize(char *out, size_t cap, const char *sym);   // hle_<symbol with non [A-Za-z0-9_] -> _> (gen.py's rule)
