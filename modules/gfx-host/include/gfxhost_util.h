// gfx-host utilities for ports: file and text helpers the core deliberately does not have.
// SPDX-License-Identifier: MIT
//
// DRAFT. The core takes data, never paths. Ports that keep their rules or variant
// seed as text files link libgfxhost_util.a, which reads and parses them into the structs of gfxhost_next.h. Nothing
// in the core calls these.
#pragma once
#include "gfxhost_next.h"

#ifdef __cplusplus
extern "C" {
#endif

// Reads a file the helper needs (the rules file itself, a replace=<file> next to it). The port supplies it so the
// helper works inside archives too. Returns a buffer the helper frees with free_fn, or NULL.
typedef struct GfxhostUtilFiles {
    uint32_t size;
    uint32_t reserved0;
    void *ctx;
    void *(*read)(void *ctx, const char *path, uint64_t *len_out);
    void (*free_fn)(void *ctx, void *buf);
} GfxhostUtilFiles;

// The rules text form (GFXHOST_RULES_FMT_V1), grammar in CONTRACTS §1.11: `<stage> <hash> [q=skip,hook,...]
// [v=<bits>] [replace=<file>] [off]`, hex hash (either case, `0x` or `0X`), `#` comments. replace paths use forward
// slashes, are relative to the rules file, and are joined to base_dir with cwalk; files->read gets the joined
// path. An absolute path (Unix, Windows drive or UNC) or a `..` segment: GFXHOST_E_INVALID with the line number.
// The result array and the GLSL and notes it points to live until gfxhost_util_rules_free.
// Notes (r12): a rule's note is its comment, the run of whole-line `#` comments directly above it
// (no blank line between; lines joined with one space), then its own trailing `# ...` comment, without the `#` and
// the blanks around the text; NULL when it has none. With GFXHOST_UTIL_RULES_STRICT in flags, a rule line without a
// non-empty `#` comment line directly above it is GFXHOST_E_INVALID with its line number (one "why" per rule: a
// comment covers only the rule right below it). A note over GFXHOST_MAX_RULE_NOTE_BYTES: GFXHOST_E_LIMIT, line number.
#define GFXHOST_UTIL_RULES_STRICT  (1u << 0)
typedef struct GfxhostUtilRules {
    uint32_t size;
    uint32_t hash_version;               // from the file's `hash=` header line, default GFXHOST_HASH_V1
    GfxhostShaderRule *rules;
    uint32_t count;
    uint32_t flags;                      // in: GFXHOST_UTIL_RULES_* (r12; reserved0 before), unknown bits ignored;
                                         // left as given
} GfxhostUtilRules;
GFXHOST_API GfxhostResult gfxhost_util_rules_load(const GfxhostUtilFiles *files, const char *path, GfxhostUtilRules *out);
GFXHOST_API GfxhostResult gfxhost_util_rules_parse(const GfxhostUtilFiles *files, const char *base_dir, const char *text,
                                             uint64_t len, GfxhostUtilRules *out);
GFXHOST_API void gfxhost_util_rules_free(GfxhostUtilRules *r);

// Copies environ into a settings array for GfxhostConfig.settings (only GFXHOST_* names, plus the aliases given), each
// entry with GFXHOST_SETTING_ORIGIN_USER (the environment is the player's or a bench's choice). Each key appears once
// in the result: when an alias's old name and its new name are both set, the new name's value
// wins; when several old names map to one new name, the first alias in the array that is set wins. It also adds
// NXGLUE_DEBUG_FACT=os_locale, the first non-empty of LC_ALL, LC_MESSAGES and LANG, unless that name is set (the menu's Auto
// language; the core reads no environment); gfxhost_util_settings_from_env_spec does the same.
typedef struct GfxhostUtilAlias {
    uint32_t size;
    uint32_t reserved0;
    const char *old_name;                // e.g. "NXGLUE_DEBUG_FEATURE:cb_vec4"
    const char *new_name;                // e.g. "NXGLUE_DEBUG_FEATURE:cb_vec4"
} GfxhostUtilAlias;
GFXHOST_API GfxhostResult gfxhost_util_settings_from_env(const GfxhostUtilAlias *aliases, uint32_t alias_count,
                                                   GfxhostSetting **out, uint32_t *count_out);
GFXHOST_API void gfxhost_util_settings_free(GfxhostSetting *s, uint32_t count);

// ---- the core settings table and port prefixes (CONTRACTS §1.14 r15, docs/SETTINGS.md)
// The core reads only GFXHOST_<X> names. Their one list is src/settings/settings.tsv (make settings-check fails the
// build when the core reads a name that is not in it); gfxhost_util_setting_info returns it, in name order.
// HOST_ABI 12 (CONTRACTS r36) appended audience .. page (the [video] settings list, §1.20): walk the array by the
// entries' size field (info[0].size), not by a port's own sizeof, so a port built against a shorter struct still steps
// right; read an appended field only when size covers it.
#define GFXHOST_SETTING_INFO_VK    (1u << 0)  // the LAS-lineage name had VK_: a port prefix P reads P_VK_<X>, else P_<X>
#define GFXHOST_SETTING_INFO_PORT  (1u << 1)  // a port default (GFXHOST_SETTING_ORIGIN_PORT) may set it; else user only
// A port value only (with GFXHOST_SETTING_INFO_PORT; owner 12-06 "no setenv to configure a library"): a game fact the
// port gives in its profile ([nvn] <X>) or its compiled defaults, never a player or launcher setting. The util
// snapshot never reads it from the environment: neither GFXHOST_<X> nor P_<X> / P_VK_<X> (a set name is warned about).
#define GFXHOST_SETTING_INFO_PORT_ONLY (1u << 2)
typedef struct GfxhostSettingInfo {
    uint32_t size;                       // sizeof(GfxhostSettingInfo)
    uint32_t flags;                      // GFXHOST_SETTING_INFO_*
    const char *name;                    // "GFXHOST_<X>"
    const char *type;                    // "bool", "int", "float" or "string"
    const char *default_value;           // the core's value when unset; NULL: built in (see description)
    const char *description;             // one line
    // HOST_ABI 12 (r36): the menu columns of settings.tsv
    uint32_t audience;                   // 0: environment / port only; 1 player, 2 advanced, 3 debug (SETDESC_AUD_*): an item
    uint32_t item_flags;                 // the item's SETDESC_F_* (settings_desc.h); 0 when audience is 0
    const char *key;                     // the item's ini key in [video]; NULL when audience is 0
    const char *page;                    // the item's menu page id ("display", "debug"); NULL when audience is 0
} GfxhostSettingInfo;
GFXHOST_API const GfxhostSettingInfo *gfxhost_util_setting_info(uint32_t *count_out);
// The entry for name (an GFXHOST_ name), or NULL.
GFXHOST_API const GfxhostSettingInfo *gfxhost_util_setting_find(const char *name);

// How a port names its settings in the environment: data, not code. One prefix P ("MYPORT"; NULL: the port profile's [port] prefix, framework CONTRACTS 5): for each
// table entry GFXHOST_<X>, the environment name P_VK_<X> (entries with GFXHOST_SETTING_INFO_VK) or P_<X> (others) is
// read too (not for a GFXHOST_SETTING_INFO_PORT_ONLY entry: no environment name at all). Precedence per key:
// GFXHOST_<X> set > the prefixed name or a rename > the port default. Every other set
// P_* name that is not in port_names is warned about once (a typo, or the wrong VK_ form). renames: explicit
// old -> new names beyond the prefix rule (new_name must be in the table; may be empty). port_defaults: GFXHOST_ keys
// of the port's tested defaults, tagged GFXHOST_SETTING_ORIGIN_PORT; a key without GFXHOST_SETTING_INFO_PORT, or
// not in the table, is GFXHOST_E_INVALID naming it.
#define GFXHOST_UTIL_ENV_NO_WARN  (1u << 0)  // don't warn about unknown P_* names
typedef struct GfxhostUtilEnvSpec {
    uint32_t size;                       // sizeof(GfxhostUtilEnvSpec)
    uint32_t flags;                      // GFXHOST_UTIL_ENV_*
    const char *prefix;                  // "MYPORT" (no trailing _); NULL: the profile's [port] prefix, else GFXHOST_ names and renames only
    const GfxhostUtilAlias *renames;
    uint32_t rename_count;
    uint32_t port_name_count;
    const char *const *port_names;       // the port's own P_* names (read by the port itself): not warned about
    const GfxhostSetting *port_defaults;
    uint32_t port_default_count;
    uint32_t reserved0;
    void (*warn)(void *ctx, const char *msg);   // NULL: stderr
    void *warn_ctx;
} GfxhostUtilEnvSpec;
// Builds the settings array for GfxhostConfig.settings (or a stage-A port's GfxhostHost.setting snapshot): every set
// GFXHOST_* name, then the renames and prefixed names (GFXHOST_SETTING_ORIGIN_USER), then the port defaults whose key
// is still missing (GFXHOST_SETTING_ORIGIN_PORT). GFXHOST_E_INVALID: spec, out or count_out NULL, spec->size too
// small, a prefix that is empty, "GFXHOST" or not [A-Z0-9_], a rename to a name outside the table or to a key the
// prefix rule already gives (two names for one knob), a bad port default (above); GFXHOST_E_NO_MEMORY.
GFXHOST_API GfxhostResult gfxhost_util_settings_from_env_spec(const GfxhostUtilEnvSpec *spec, GfxhostSetting **out,
                                                         uint32_t *count_out);
// The port profile file this run reads (framework CONTRACTS 3.1, shared/profile; an app of many port units gives the
// selected unit's). Call it before gfxhost_util_settings_from_env_spec (the file is read at the first lookup);
// NXGLUE_PROFILE (the player's or launcher's) still wins. path NULL = the default (nxglue.profile beside the
// executable), "none" = no profile. GFXHOST_OK; GFXHOST_E_INVALID: the file was already read (nothing changes; warned
// on stderr) or the path is too long (last_error names which).
GFXHOST_API GfxhostResult gfxhost_util_profile_use(const char *path);

// Layers the user's settings over a port's tested defaults into one array for GfxhostConfig.settings, with the origin
// of each entry tagged (r12): every user entry, in order, with GFXHOST_SETTING_ORIGIN_USER, then each
// port default whose key no user entry has, in order, with GFXHOST_SETTING_ORIGIN_PORT (the origin fields given are
// ignored). Keys and values are copied; free the result with gfxhost_util_settings_free. user and port_defaults may
// be NULL with a count of 0. GFXHOST_OK; GFXHOST_E_INVALID: out or count_out NULL, a count with a NULL array, an
// element whose size isn't sizeof(GfxhostSetting), a NULL key or value, or a key given twice within one list
// (last_error names it); GFXHOST_E_NO_MEMORY. A port default for a library knob is not refused here (the helper
// doesn't know the library's knobs): gfxhost_create refuses it.
GFXHOST_API GfxhostResult gfxhost_util_settings_merge(const GfxhostSetting *user, uint32_t user_count,
                                                  const GfxhostSetting *port_defaults, uint32_t port_count,
                                                  GfxhostSetting **out, uint32_t *count_out);

// The platform's default cache folder for GfxhostConfig.cache_root (the core never looks for one itself), UTF-8:
//  - Linux: $XDG_CACHE_HOME/gfx-host, else $HOME/.cache/gfx-host;
//  - macOS: $HOME/Library/Caches/gfx-host;
//  - Windows: %LOCALAPPDATA%\gfx-host (FOLDERID_LocalAppData) once a Windows build of this helper exists; until then
//    the helper isn't built there (it uses POSIX file calls);
// Writes it NUL-terminated into buf. GFXHOST_OK; GFXHOST_E_INVALID: buf NULL or n 0; GFXHOST_E_LIMIT: n too small (buf
// gets ""); GFXHOST_E_NOT_FOUND: the variables are not set (buf gets "").
// Reads the environment (this is port-side code).
GFXHOST_API GfxhostResult gfxhost_util_default_cache_root(char *buf, uint32_t n);

// Clears the whole cache under root: the explicit "clear cache" action for a port's menu or a command line, never a
// setting (GFXHOST_CACHE_RESET clears only one game's caches). Removes every v<N>/ subtree (N decimal digits: the
// SPIR-V, driver and game folders of every cache format); keeps root itself, <root>/.lock and anything else it
// doesn't recognise (debug/, a port's own files, vfoo/). Takes <root>/.lock exclusively, non-blocking (CONTRACTS
// §2.5): an instance holds it only while it writes, so clearing under an idle running game is allowed and safe (the
// game rebuilds what it misses). flags are reserved and must be 0. GFXHOST_OK, also when root doesn't exist (nothing
// to clear); GFXHOST_E_INVALID: root NULL, or flags != 0; GFXHOST_E_BUSY: another process is writing (the lock is
// held; nothing removed); GFXHOST_E_IO: root is not a folder, or an entry couldn't be removed (the rest still is; on
// Windows an entry another process has open can be one of them, and last_error names the first).
// The lock is an advisory shared / exclusive lock on <root>/.lock: flock on POSIX, LockFileEx on Windows.
GFXHOST_API GfxhostResult gfxhost_util_cache_clear(const char *root, uint32_t flags);

#ifdef __cplusplus
}
#endif
