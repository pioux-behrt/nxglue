// gfx-host: versions, result names and the per-thread last error (CONTRACTS §0 r5, §1.1).
// SPDX-License-Identifier: MIT
#include <stdio.h>

#include "api.h"

// The text kept is the message's first ERR_MAX - 1 bytes; gfxhost_last_error still returns the full length (§1.1),
// so a message longer than that (a long key or name in the detail) reads back cut, with its true length.
#define ERR_MAX 2048u
static _Thread_local char t_err[ERR_MAX];
static _Thread_local uint32_t t_len;   // full length (may exceed what t_err holds)

void gfxhost__clear_error(void) {
    t_len = 0;
    t_err[0] = 0;
}

GfxhostResult gfxhost__ok(GfxhostResult r) {
    gfxhost__clear_error();
    return r;
}

GfxhostResult gfxhost__fail(GfxhostResult r, const char *call, const char *fmt, ...) {
    char detail[ERR_MAX];
    va_list ap;
    va_start(ap, fmt);
    int dl = vsnprintf(detail, sizeof detail, fmt, ap);   // the detail's full length
    va_end(ap);
    const char *name = gfxhost_result_name(r);
    snprintf(t_err, sizeof t_err, "%s: %s: %s", call, name, detail);
    uint64_t full = strlen(call) + 2 + strlen(name) + 2 + (uint64_t)(dl < 0 ? 0 : dl);
    t_len = full > UINT32_MAX ? UINT32_MAX : (uint32_t)full;
    return r;
}

uint32_t gfxhost_last_error(GfxhostInstance *inst, char *buf, uint32_t n) {
    (void)inst;   // per thread, not per instance (inst may be NULL after a failed create)
    if (buf && n) {
        uint32_t have = t_len < ERR_MAX - 1 ? t_len : ERR_MAX - 1;
        uint32_t c = have < n - 1 ? have : n - 1;
        memcpy(buf, t_err, c);
        buf[c] = 0;
    }
    return t_len;
}

const char *gfxhost_result_name(GfxhostResult r) {
    switch (r) {
    case GFXHOST_OK: return "GFXHOST_OK";
    case GFXHOST_PENDING: return "GFXHOST_PENDING";
    case GFXHOST_FROZEN: return "GFXHOST_FROZEN";
    case GFXHOST_E_INVALID: return "GFXHOST_E_INVALID";
    case GFXHOST_E_ABI: return "GFXHOST_E_ABI";
    case GFXHOST_E_UNSUPPORTED: return "GFXHOST_E_UNSUPPORTED";
    case GFXHOST_E_NO_MEMORY: return "GFXHOST_E_NO_MEMORY";
    case GFXHOST_E_DEVICE: return "GFXHOST_E_DEVICE";
    case GFXHOST_E_DEVICE_LOST: return "GFXHOST_E_DEVICE_LOST";
    case GFXHOST_E_CONFLICT: return "GFXHOST_E_CONFLICT";
    case GFXHOST_E_STALE: return "GFXHOST_E_STALE";
    case GFXHOST_E_NOT_FOUND: return "GFXHOST_E_NOT_FOUND";
    case GFXHOST_E_HASH_VERSION: return "GFXHOST_E_HASH_VERSION";
    case GFXHOST_E_MODULE_VERSION: return "GFXHOST_E_MODULE_VERSION";
    case GFXHOST_E_BUSY: return "GFXHOST_E_BUSY";
    case GFXHOST_E_TIMEOUT: return "GFXHOST_E_TIMEOUT";
    case GFXHOST_E_WRONG_LANE: return "GFXHOST_E_WRONG_LANE";
    case GFXHOST_E_HASH_ZERO: return "GFXHOST_E_HASH_ZERO";
    case GFXHOST_E_GLSL_ABI: return "GFXHOST_E_GLSL_ABI";
    case GFXHOST_E_BUDGET: return "GFXHOST_E_BUDGET";
    case GFXHOST_E_NO_PRESENT: return "GFXHOST_E_NO_PRESENT";
    case GFXHOST_E_NOT_RECORDING: return "GFXHOST_E_NOT_RECORDING";
    case GFXHOST_E_LIMIT: return "GFXHOST_E_LIMIT";
    case GFXHOST_E_IO: return "GFXHOST_E_IO";
    default: return "GFXHOST_UNKNOWN";
    }
}

uint32_t gfxhost_version(void) { return GFXHOST__VERSION; }

