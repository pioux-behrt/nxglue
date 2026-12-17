// gfx-host: the driver-environment cache key.
// The one documented place where the library reads the process environment: read only, only the
// GFXHOST_DRIVER_ENV_V1 names, only for the driver cache key, never for behaviour, and once, inside gfxhost_create.
// The list has patterns (PAN_*, MESA_*, *_DEBUG), so it walks environ instead of asking for names one by one.
// SPDX-License-Identifier: MIT
#include <stddef.h>
#include <stdint.h>
#include <string.h>

uint64_t gfxhost__driver_env_hash(void);

extern char **environ;

// GFXHOST_DRIVER_ENV_V1: the compile-affecting driver variables (changing the list bumps the version, which is part
// of the key)
static const char *const k_prefixes[] = { "PAN_", "MESA_", "TU_", "RADV_", "ACO_", "NIR_", "LVP_", "GALLIUM_" };
static const char *const k_names[] = { "TU_DEBUG", "RADV_PERFTEST", "MALI_SHADER_OPTIONS" };
static const char k_suffix[] = "_DEBUG";

static int driver_var(const char *e, size_t name_len) {
    if (name_len >= 8 && memcmp(e, "GFXHOST_", 8) == 0) return 0;   // the library's own names are settings
    if (name_len >= 7 && memcmp(e, "NXGLUE_", 7) == 0) return 0;     // (and the framework's)
    for (size_t i = 0; i < sizeof k_names / sizeof k_names[0]; i++)
        if (strlen(k_names[i]) == name_len && memcmp(e, k_names[i], name_len) == 0) return 1;
    for (size_t i = 0; i < sizeof k_prefixes / sizeof k_prefixes[0]; i++) {
        size_t l = strlen(k_prefixes[i]);
        if (name_len > l && memcmp(e, k_prefixes[i], l) == 0) return 1;
    }
    size_t s = sizeof k_suffix - 1;
    return name_len > s && memcmp(e + name_len - s, k_suffix, s) == 0;
}

static uint64_t fnv1a(const char *s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 0x100000001b3ull;
    return h;
}

// 0 when no driver variable is set, so the plain driver folder doesn't depend on unrelated variables
uint64_t gfxhost__driver_env_hash(void) {
    uint64_t sum = 0, n = 0;
    for (char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq || !driver_var(*e, (size_t)(eq - *e))) continue;
        sum += fnv1a(*e);   // order-independent: environ order differs between launchers
        n++;
    }
    if (!n) return 0;
    uint64_t h = 1u /* GFXHOST_DRIVER_ENV_V1 */ * 0x9e3779b97f4a7c15ull ^ sum ^ (n << 56);
    h ^= h >> 33, h *= 0xff51afd7ed558ccdull, h ^= h >> 33;
    return h ? h : 1;
}
