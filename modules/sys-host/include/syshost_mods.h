// sys-host: data mods: the mods folder scan, the mod.toml manifest (format 1), the load order and grants (the state
// file), and the RomFS layers handed to syshost_romfs_open (SYSHOST_ROMFS_VERSION 3). Modding API M1 (2026-11-20):
// SYSHOST_ABI 9 (additive: this header). Contract: sys-host CONTRACTS 4.12;
// formats: docs/MODDING.md (framework).
// File reads (and the state file's writes) only: no instance, no Horizon calls. Standalone: a port that is not on
// core/rt gets RomFS mods from this header and syshost_romfs.h alone. Design references: Ryujinx ModLoader and
// Power Moon Recomp mods.c (both MIT) for the folder layouts and the first-wins order.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "syshost_romfs.h"

#if defined(_WIN32)
#  define SYSHOST_MODS_API
#else
#  define SYSHOST_MODS_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

#define SYSHOST_MODS_MANIFEST_VERSION 1u   // mod.toml format (docs/MODDING.md s3); a mod's `api` is NXMOD_API

// ---- limits
#define SYSHOST_MODS_MAX            256u      // mods scanned
#define SYSHOST_MODS_FILES_PER_MOD  65536u
#define SYSHOST_MODS_FILES_TOTAL    262144u
#define SYSHOST_MODS_PATH_MAX       512u      // a RomFS path, bytes
#define SYSHOST_MODS_DEPTH_MAX      32u
#define SYSHOST_MODS_MANIFEST_MAX   65536u    // mod.toml bytes

// ---- tiers (a library constant, NXGLUE_DEBUG_TEST=mods_tier; the Mods page's first row)
#define SYSHOST_MODS_OFF   0u   // no scan, no layers: today's behaviour exactly
#define SYSHOST_MODS_DATA  1u   // default: files, aliases, options, watches, HUD lines
#define SYSHOST_MODS_FULL  2u   // also mem_write / hooks / hook_override, each after the player's grant
#define SYSHOST_MODS_PROFILE 0xFFFFFFFFu   // SyshostModsScan.tier: read the setting NXGLUE_DEBUG_TEST=mods_tier (default data)

// ---- permissions a manifest may ask for (`permissions = [...]`); same bits as NXMOD_PERM_*
#define SYSHOST_MOD_PERM_MEM_WRITE     0x1u
#define SYSHOST_MOD_PERM_HOOKS         0x2u
#define SYSHOST_MOD_PERM_HOOK_OVERRIDE 0x4u

// ---- status (closed set; same values as NXMOD_ST_*)
#define SYSHOST_MOD_ST_OK            0u
#define SYSHOST_MOD_ST_OFF           1u
#define SYSHOST_MOD_ST_OTHER_GAME    2u
#define SYSHOST_MOD_ST_WRONG_BUILD   3u
#define SYSHOST_MOD_ST_API_TOO_NEW   4u
#define SYSHOST_MOD_ST_BAD_MANIFEST  5u
#define SYSHOST_MOD_ST_MISSING_DEP   6u
#define SYSHOST_MOD_ST_MOD_CONFLICT  7u
#define SYSHOST_MOD_ST_NEEDS_TIER    8u
#define SYSHOST_MOD_ST_NEEDS_GRANT   9u
#define SYSHOST_MOD_ST_NEEDS_REGEN  10u   // set by nxmod at bind time, never by the scan
#define SYSHOST_MOD_ST_CODE_ONLY    11u
#define SYSHOST_MOD_ST_TOO_BIG      12u
#define SYSHOST_MOD_ST_UNSAFE_PATH  13u
#define SYSHOST_MOD_ST_FAILED       14u   // set by nxmod at run time

// ---- the folder layout a mod was found in
#define SYSHOST_MOD_LAYOUT_PLAIN     0u   // mods/<Mod>/romfs
#define SYSHOST_MOD_LAYOUT_CONTENTS  1u   // mods/<Mod>/contents/<tid>/romfs or mods/<Mod>/atmosphere/contents/<tid>/romfs
#define SYSHOST_MOD_LAYOUT_RYUJINX   2u   // mods/contents/<tid>/<Mod>/romfs
#define SYSHOST_MOD_LAYOUT_LOOSE     3u   // mods/romfs (id "loose")

typedef struct SyshostModsScan {
    uint32_t size;               // sizeof(SyshostModsScan)
    uint32_t tier;               // SYSHOST_MODS_* or SYSHOST_MODS_PROFILE. OFF returns an empty list without touching
                                 // the disk; otherwise a tier saved in the state file (the Mods page's row) wins
    const char *dir;             // the mods folder (<data root>/mods); the setting NXGLUE_MODS_DIR wins when set
    const char *state_file;      // mods-state.ini beside the player's settings file (NULL: nothing saved, new-mod order)
    uint64_t title_id;           // the game's (0: unknown; mods naming a title id are then listed OTHER_GAME)
    const char *build_id_hex;    // main's build id, hex (NULL: unknown; mods with `build` get WRONG_BUILD)
    uint32_t api;                // the host's NXMOD_API (a mod's api above it: API_TOO_NEW; 0 counts as 1)
    uint32_t reserved0;
    const char *prefix;          // unused (the tier is a library constant, no port alias); kept for the struct layout
} SyshostModsScan;

typedef struct SyshostMods SyshostMods;

typedef struct SyshostMod {
    uint32_t size;               // sizeof(SyshostMod)
    uint32_t status;             // SYSHOST_MOD_ST_*
    uint32_t layout;             // SYSHOST_MOD_LAYOUT_*
    uint32_t on;                 // the player's switch (state file; a new mod starts on)
    const char *id, *name, *version, *authors, *description;   // authors comma-joined; "" when absent
    const char *folder;          // the mod folder (host path)
    const char *romfs;           // its romfs/ folder (NULL: none)
    const char *why;             // status detail, "" when OK
    uint32_t perms_wanted, perms_granted;
    int32_t priority;            // first placement only
    uint32_t has_code;           // an exefs/ or exefs_patches/ part was found (never applied)
    uint32_t n_aliases, n_options, n_watches, n_huds, n_hooks;
    uint32_t saves_own;          // `saves = "own"`
    uint64_t manifest_hash;      // FNV-1a 64 of mod.toml's bytes (0: no manifest); grants are tied to it + version
    uint32_t files;              // regular files in its romfs/ (counted at the scan, within the limits)
    uint32_t n_warnings;         // manifest warnings (unknown keys and tables), one per line in `warnings`
    const char *warnings;        // "line 7: unknown key 'colour'\n..." ("" none)
    const char *title;           // `title` as written ("" none)
} SyshostMod;

// Scans s->dir (all accepted layouts), reads each mod.toml and the state file, sets every status. Never fails for a
// bad mod (its status says why); NULL only for a bad argument or no memory (why set). A missing folder: an empty list.
SYSHOST_MODS_API SyshostMods *syshost_mods_scan(const SyshostModsScan *s, char *why, size_t why_size);
SYSHOST_MODS_API void syshost_mods_free(SyshostMods *m);

SYSHOST_MODS_API uint32_t syshost_mods_count(const SyshostMods *m);   // in load order (index 0 wins)
SYSHOST_MODS_API int syshost_mods_get(const SyshostMods *m, uint32_t i, SyshostMod *out);   // 0 ok, -1
SYSHOST_MODS_API int64_t syshost_mods_find(const SyshostMods *m, const char *id);         // index, -1 none

// The player's changes (the Mods page). Each writes the state file at once and applies at the next start
// (syshost_mods_changed says whether any was made this run).
SYSHOST_MODS_API int syshost_mods_set_on(SyshostMods *m, uint32_t i, uint32_t on);
SYSHOST_MODS_API int syshost_mods_move(SyshostMods *m, uint32_t i, uint32_t to);
SYSHOST_MODS_API int syshost_mods_grant(SyshostMods *m, uint32_t i, uint32_t perms);   // replaces the grant set
SYSHOST_MODS_API int syshost_mods_set_tier(SyshostMods *m, uint32_t tier);
SYSHOST_MODS_API uint32_t syshost_mods_changed(const SyshostMods *m);
// The tier this scan used (SYSHOST_MODS_*), and the parse of a tier word ("off" / "data" / "full", also 0 / 1 / 2;
// anything else: -1)
SYSHOST_MODS_API uint32_t syshost_mods_tier(const SyshostMods *m);
SYSHOST_MODS_API int syshost_mods_tier_parse(const char *s);
// The runtime switches the scan read for nxmod (M2b, 2026-12-01; additive, rides the next SYSHOST_ABI step): profile
// [hos] mod_mem_watch (NXGLUE_DEBUG_TEST=mod_mem_watch: watches and HUD values) and [hos] mod_hooks (NXGLUE_DEBUG_TEST=mod_hooks: the hook
// registry, M4), both off by default; 0 with tier off. Same bits as NXMOD_F_*.
#define SYSHOST_MODS_F_MEM_WATCH 0x1u
#define SYSHOST_MODS_F_HOOKS     0x2u
SYSHOST_MODS_API uint32_t syshost_mods_features(const SyshostMods *m);
// A status's word ("OK", "NEEDS_GRANT" ...; "?" unknown)
SYSHOST_MODS_API const char *syshost_mods_status_name(uint32_t status);

// A mod's options ([[option]] in mod.toml), stored in the state file as [option.<id>] key = value.
SYSHOST_MODS_API int syshost_mods_option_get(const SyshostMods *m, uint32_t i, const char *key, char *buf, size_t n);
SYSHOST_MODS_API int syshost_mods_option_set(SyshostMods *m, uint32_t i, const char *key, const char *value);

// The manifest's declared parts, for nxmod (watches, HUD lines, hooks) as raw key/value tables: entry j of kind
// "watch" | "hud" | "hook" | "option" | "romfs.alias", key -> value text (NULL: no such key). Read-only.
SYSHOST_MODS_API uint32_t syshost_mods_table_count(const SyshostMods *m, uint32_t i, const char *kind);
SYSHOST_MODS_API const char *syshost_mods_table_value(const SyshostMods *m, uint32_t i, const char *kind, uint32_t j,
                                                      const char *key);

// ---- the RomFS layers (SyshostRomfsLayer, SyshostRomfsOpen.layers: syshost_romfs.h version 3)
// The enabled mods' layers in load order (valid until syshost_mods_free): mods with status OK or NEEDS_GRANT that
// are on and have a romfs/ folder or aliases. A port's fs service passes them to the syshost_romfs_open it already
// makes; tier OFF or no enabled mod: n = 0 (and the image is the one without mods). Layer i's name is the mod id;
// syshost_romfs_conflicts gives the conflict report after the open (layer indices; syshost_mods_layer_mod maps one
// to its mod).
SYSHOST_MODS_API int syshost_mods_layers(const SyshostMods *m, const SyshostRomfsLayer **layers, uint32_t *n);
SYSHOST_MODS_API int64_t syshost_mods_layer_mod(const SyshostMods *m, uint32_t layer);   // mod index, -1 none
// One log line: "mods: 3 found, 2 on (fr-menus, bigger-text), 1 needs permission, 1 off, 0 errors (tier data)"
SYSHOST_MODS_API void syshost_mods_describe(const SyshostMods *m, char *buf, size_t n);
// FNV-1a 64 over the enabled mods' ids, versions and manifest hashes in order: the "mods-<hash>" save folder name
// for mods with saves = "own", and the crash notice's mod set.
SYSHOST_MODS_API uint64_t syshost_mods_set_hash(const SyshostMods *m);

// ---- the Mods page (modding API M2a, 2026-11-30; additive: one call, no struct changed). A settings_desc.h list
// (owner "syshost", section "mods", page "mods": the menu's Gameplay tab, section "Mods") made from this scan: row
// "Mods" (the tier: Off / Data only / Full), row "Mods folder" (read-only text: folder, NULL "mods"), then one switch
// per mod in load order, labelled with its name, the status, version, authors and description as the row's
// player_help. Every row is NO_PERSIST (the state file holds the choices) and RESTART: a change is written to the state
// file at once and the row is pending (the menu's restart mark) until the next start. A mod the scan cannot use
// (another game, a bad manifest ...) is shown off and locked. The port hands the list to its menu as it does its
// other lists (gfxhost_menu_add_settings); no port menu code. Built once, valid until syshost_mods_free; the menu's
// callbacks may run on another thread than the scan's, but never at the same time as another call on m.
struct SetdescList;
SYSHOST_MODS_API const struct SetdescList *syshost_mods_settings(SyshostMods *m, const char *folder);

#ifdef __cplusplus
}
#endif
