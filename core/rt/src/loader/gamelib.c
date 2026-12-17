// Loads the recompiled game code: a shared library built from the player's own game files. File name, entry name
// and id come from the profile. Looked for at the GAME_LIB knob, next to the executable (the host's resource_path),
// then in the game folder. SPDX-License-Identifier: MIT
#include "../kernel/internal.h"

#include "nxplat_dl.h"   // (shared/plat)

static const NxrtGamelibTables *g_tables;
static const NxrtSdkPlan *g_plan;      // the library's SDK bind plan (NXRT_SDK_PLAN_SYMBOL; NULL: none)
static char g_error[256];
static bool g_tried;

void nxrt_gamelib_shutdown(void) { g_tables = NULL; g_plan = NULL; g_tried = false; g_error[0] = 0; }   // (the library stays mapped)

static const char *lib_id(void) { return nxrt_k.prof.gamelib_id ? nxrt_k.prof.gamelib_id : "dev"; }

// The library's id file (<library>.id, written next to it by the build): read without loading the library.
static bool id_matches(const char *lib) {
    char path[1100], id[128] = {0};
    snprintf(path, sizeof path, "%s.id", lib);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(id, 1, sizeof id - 1, f);
    fclose(f);
    while (n && (id[n - 1] == '\n' || id[n - 1] == '\r')) id[--n] = 0;
    return !strcmp(id, lib_id());
}

static bool exists(const char *p) {
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL;
}

// The places to look, in order. Returns how many were filled; *given: the first one is the knob's.
static int candidates(const char *game_dir, char out[3][1100], bool *given) {
    int n = 0;
    const char *name = nxrt_k.prof.gamelib_name;
    const NxrtHost *h = &nxrt_k.host;
    const char *env = nxrt_env("NXGLUE_DEBUG_TEST:game_lib");
    *given = env && *env;
    if (*given) snprintf(out[n++], 1100, "%s", env);
    if (!name) return n;
    char exe_side[1024];
    if (h->resource_path && h->resource_path(h->ctx, name, exe_side, sizeof exe_side) && exists(exe_side))
        snprintf(out[n++], 1100, "%s", exe_side);
    if (game_dir) snprintf(out[n++], 1100, "%s/%s", game_dir, name);
    return n;
}

bool nxrt_gamelib_present(const char *game_dir) {
    if (g_tables) return true;
    char c[3][1100];
    bool given;
    int n = candidates(game_dir, c, &given);
    for (int i = 0; i < n; i++)
        if (exists(c[i]) && id_matches(c[i])) return true;
    return false;
}

static const NxrtGamelibTables *open_lib(const char *path) {
    typedef const NxrtGamelibTables *(*Entry)(void);
    const char *entry_name = nxrt_k.prof.gamelib_entry;
    if (!entry_name) { snprintf(g_error, sizeof g_error, "the profile names no game code entry"); return NULL; }
    void *h = nxplat_dl_open(path, NXPLAT_DL_LOCAL);
    if (!h) { snprintf(g_error, sizeof g_error, "%s", nxplat_dl_error()); return NULL; }
    Entry entry;
    void *sym = nxplat_dl_sym(h, entry_name);
    memcpy(&entry, &sym, sizeof entry);
    const NxrtSdkPlan *plan = (const NxrtSdkPlan *)nxplat_dl_sym(h, NXRT_SDK_PLAN_SYMBOL);
    if (!entry) { snprintf(g_error, sizeof g_error, "%.200s: not game code", path); return NULL; }
    const NxrtGamelibTables *t = entry();
    uint32_t want = nxrt_k.prof.guest_bits == 32 ? NXRT_GAMELIB_ABI_A32 : NXRT_GAMELIB_ABI;   // (A32: 32-bit tables)
    if (!t || t->abi != want || !t->id || strcmp(t->id, lib_id())) {
        snprintf(g_error, sizeof g_error, "%.200s was built for another version", path);
        return NULL;  // (left loaded: nothing of it runs)
    }
    g_plan = plan;
    return t;
}

// Once; later calls return the first result. false: why says what is wrong.
bool nxrt_gamelib_load(const char *game_dir, char *why, size_t why_size) {
    if (!g_tried) {
        g_tried = true;
        snprintf(g_error, sizeof g_error, "the game code hasn't been built yet (see the port's README)");
        char c[3][1100];
        bool given;
        int n = candidates(game_dir, c, &given);
        for (int i = 0; i < n && !g_tables; i++) {
            if (!exists(c[i])) continue;
            if (!(given && i == 0) && !id_matches(c[i])) {   // (the knob's library is loaded as given: its own id decides)
                snprintf(g_error, sizeof g_error, "%.200s was built for another version", c[i]);
                continue;
            }
            g_tables = open_lib(c[i]);
            if (g_tables) {
                char mods[160] = "";
                for (uint32_t k = 0; k < g_tables->nmodules && k < NXRT_GAMELIB_MAX_MODULES; k++)
                    snprintf(mods + strlen(mods), sizeof mods - strlen(mods), "%s%s %llu", k ? ", " : "",
                             g_tables->modules[k].name, g_tables->abi == NXRT_GAMELIB_ABI_A32
                                 ? U(*(const uint32_t *)(const void *)g_tables->modules[k].count) : U(*g_tables->modules[k].count));
                LOG("[gamelib] %s (functions: %s)\n", c[i], mods);
            }
        }
    }
    if (!g_tables && why) snprintf(why, why_size, "%s", g_error);
    return g_tables != NULL;
}

const NxrtGamelibTables *nxrt_gamelib_tables(void) { return g_tables; }
const NxrtSdkPlan *nxrt_gamelib_sdk_plan(void) { return g_tables ? g_plan : NULL; }
