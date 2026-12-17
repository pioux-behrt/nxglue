// The game's RomFS for a port's fs service (and its movie player): sys-host's virtual image (syshost_romfs.h) laid
// out over the extracted romfs/ folder, with core/rt's applied mods (nxrt_mods: <NXRT_MODS_DIR>/<id>, a romfs/ folder)
// as sys-host mod layers in the player's list order (the first wins a path; sys-host's rules, CONTRACTS 4.12:
// replace, add, case-insensitive match). Each mod's replaced / added / skipped counts are tallied on its NxrtModInfo
// (the menu's mods page). Before this, ports built their own file index and overlay over the image (dup-fix B2).
// nxrt_bridge_gamedata_open (ABI 4) takes the game folder instead and lets sys-host pick the base source.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "syshost_gamedata.h"
#include "nxglue_rt_bridge.h"

// Version 4 (NXRT_BRIDGE_ABI 4, game-data sources M1): the base may be any sys-host source (syshost_gamedata.h);
// a mod file counts as replacing when sys-host says its path is the base's (syshost_romfs_file_replaced), so the
// tallies need no folder.
typedef struct { const char *folder, *data_root, *override; uint32_t max_fds; char *note; size_t note_size;
                 const char *top, *top_name; } OpenArgs;

static SyshostRomfs *open_with_mods(const OpenArgs *a, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!a->folder && !a->data_root) {
        if (why && why_size) snprintf(why, why_size, "no folder");
        return NULL;
    }
    NxrtModFile *mf = NULL;
    int nmf = nxrt_mods_files(&mf);   // (scans once; marks the applied mods; zeroes their tallies)
    int nm = nxrt_mods_count();
    const size_t cap = (size_t)(nm > 0 ? nm : 0) + 1;   // (+1: the caller's top layer, or none)
    SyshostRomfsLayer *layers = calloc(cap, sizeof *layers);
    char (*dirs)[600] = calloc(cap, sizeof *dirs);
    int *layer_of = calloc(cap, sizeof *layer_of);
    if (!layers || !dirs || !layer_of) {
        free(layers), free(dirs), free(layer_of), nxrt_mods_files_free(mf, nmf);
        if (why && why_size) snprintf(why, why_size, "out of memory");
        return NULL;
    }
    uint32_t nl = 0;
    if (a->top && a->top[0]) layers[nl++] = (SyshostRomfsLayer){a->top, a->top_name ? a->top_name : "top", NULL, 0, 0};
    for (int i = 0; i < nm; i++) {
        const NxrtModInfo *m = nxrt_mods_get(i);
        layer_of[i] = -1;
        if (!m || !m->applied) continue;
        snprintf(dirs[nl], sizeof dirs[nl], NXRT_MODS_DIR "/%s", m->id);
        layers[nl] = (SyshostRomfsLayer){dirs[nl], m->name, NULL, 0, 0};
        layer_of[i] = (int)nl++;
    }
    SyshostRomfs *r;
    if (a->folder) {
        SyshostRomfsOpen o = {sizeof o, a->max_fds, a->folder, nl ? layers : NULL, nl, 0, NULL};
        r = syshost_romfs_open(&o, why, why_size);
    } else {
        SyshostGamedataOpen o = {sizeof o, a->max_fds, a->data_root, nl ? layers : NULL, nl, SYSHOST_GAMEDATA_AUTO, 0, 0,
                                 a->override, a->note, a->note_size};
        r = syshost_gamedata_open(&o, why, why_size);
    }
    for (int k = 0; r && k < nmf; k++) {
        int64_t idx = syshost_romfs_find(r, mf[k].rel);
        int lay = mf[k].mod >= 0 && mf[k].mod < nm ? layer_of[mf[k].mod] : -1;
        if (idx >= 0 && lay >= 0 && syshost_romfs_file_layer(r, (uint32_t)idx) == lay) {
            mf[k].used = true;
            nxrt_mods_tally(mf[k].mod, syshost_romfs_file_replaced(r, (uint32_t)idx) == 1 ? NXRT_MOD_REPLACED : NXRT_MOD_ADDED);
        } else {
            nxrt_mods_tally(mf[k].mod, NXRT_MOD_SKIPPED);   // (an unsafe name or path sys-host skips)
        }
    }
    nxrt_mods_files_free(mf, nmf);
    free(layers), free(dirs), free(layer_of);
    return r;
}

SyshostRomfs *nxrt_bridge_romfs_open(const char *folder, uint32_t max_fds, char *why, size_t why_size) {
    if (!folder) {
        if (why && why_size) snprintf(why, why_size, "no folder");
        return NULL;
    }
    OpenArgs a = {folder, NULL, NULL, max_fds, NULL, 0, NULL, NULL};
    return open_with_mods(&a, why, why_size);
}

SyshostRomfs *nxrt_bridge_gamedata_open(const char *data_root, const char *settings_prefix, uint32_t max_fds,
                                        char *note, size_t note_size, char *why, size_t why_size) {
    return nxrt_bridge_gamedata_open_top(data_root, settings_prefix, NULL, NULL, max_fds, note, note_size, why, why_size);
}

SyshostRomfs *nxrt_bridge_gamedata_open_top(const char *data_root, const char *settings_prefix, const char *top,
                                            const char *top_name, uint32_t max_fds, char *note, size_t note_size,
                                            char *why, size_t why_size) {
    if (note && note_size) note[0] = 0;
    if (!data_root) {
        if (why && why_size) snprintf(why, why_size, "no game folder");
        return NULL;
    }
    (void)settings_prefix;   // (the override is a launcher setting: NXGLUE_GAMEDATA, one name for every port)
    const char *ov = getenv("NXGLUE_GAMEDATA");
    OpenArgs a = {NULL, data_root, ov && ov[0] ? ov : NULL, max_fds, note, note_size, top, top_name};
    return open_with_mods(&a, why, why_size);
}
