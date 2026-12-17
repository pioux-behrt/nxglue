/* nxglue_envbool.h: one parser for boolean environment / setting values (owner 11-25, env-flags).
 *
 *   nxglue_env_bool(v, def)
 *     v == NULL or "" ................ def                (unset, or set empty)
 *     "0" "off" "false" "no" ......... 0                  (case-insensitive, surrounding blanks ignored)
 *     "1" "on" "true" "yes" .......... 1
 *     a whole number ................. nonzero is 1, zero is 0   ("2" is on, "00" is off)
 *     anything else .................. 1                  (a flag set to some other text stays set, as before)
 *
 * Why: several libraries tested only whether the variable was set, so X=0 turned the flag ON (NXGLUE_DEBUG_LOG=prof=0 ran the profiler).
 * Rule for every boolean setting: =0 means off everywhere; the default is the caller's def (a NO_ flag and a debug
 * flag both pass 0; a default-on feature passes 1).
 *
 * Vendored: the canonical copy is shared/envbool/nxglue_envbool.h; each module carries the same bytes (COPIES.tsv,
 * tools/sync_shared.sh). Static inline, header only: two libraries in one process never share a symbol.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NXGLUE_ENVBOOL_H_V1
#define NXGLUE_ENVBOOL_H_V1
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static inline int nxglue_env_bool(const char *v, int def) {
    if (!v) return def;
    while (*v == ' ' || *v == '\t') v++;
    size_t n = strlen(v);
    while (n && (v[n - 1] == ' ' || v[n - 1] == '\t' || v[n - 1] == '\n' || v[n - 1] == '\r')) n--;
    if (!n) return def;
    char w[8];
    if (n < sizeof w) {
        memcpy(w, v, n);
        w[n] = 0;
        if (!strcasecmp(w, "off") || !strcasecmp(w, "false") || !strcasecmp(w, "no")) return 0;
        if (!strcasecmp(w, "on") || !strcasecmp(w, "true") || !strcasecmp(w, "yes")) return 1;
    }
    char *end;
    long x = strtol(v, &end, 10);
    if (end == v + n) return x != 0;
    return 1;
}

#endif
