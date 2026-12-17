// SPDX-License-Identifier: MIT
// The NVN API version the device reports (nvnDeviceGetInteger 0 / 1): the two port values GFXHOST_API_MAJOR /
// GFXHOST_API_MINOR (typed profile fields, read through the host's setting callback; CONTRACTS 1.25). The game's
// SDK is not passed in (NXGLUE_ABI 3): a port that needs 55 or a minor above 207 says so in its profile.
// Pure (no driver, no environment access here): objects.c passes the two values in.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

// emaj / emin: the GFXHOST_API_MAJOR / _MINOR strings (NULL or 0: not set). Major 55 only when the profile says so,
// else 53; minor the profile's, else 207. src gets a short note of where the value came from.
void gfxhost__apiver_resolve(const char *emaj, const char *emin, uint32_t *api_major, uint32_t *api_minor,
                             char *src, size_t srclen) {
    long pm = emaj ? strtol(emaj, NULL, 0) : 0, pn = emin ? strtol(emin, NULL, 0) : 0;
    *api_major = pm == 55 ? 55u : 53u;
    *api_minor = pn > 0 ? (uint32_t)pn : 207u;
    snprintf(src, srclen, "major %s, minor %s", pm > 0 ? "profile" : "default", pn > 0 ? "profile" : "default");
}
