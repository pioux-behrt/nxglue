/* config.h: the port-side settings aggregator (settings_desc.h v1; design research/menu-settings-split-20261113.md
 * sections 2.6-2.8, 3.2, 3.5 and 5.4). Vendored, hash-checked pair config.h + config.c: canonical copy in gfx-host
 * port/config/, the same bytes in every port (tools/vendored.sha256). A port supplies tables only (CfgPort: prefix,
 * ini names, aliases, page order, its own lists); this file does the rest:
 *
 *   - collects every list (the libraries' static lists, the port's own), checks versions, sizes, keys and env
 *     suffixes (no key twice in one section, no env suffix twice across lists: cfg_check);
 *   - resolves each item once: default < port default < ini (sections, then legacy flat keys) < env (<LIB>_<X> over
 *     <P>_<X>) < command line;
 *   - holds the values of port lists (a list with NULL callbacks is stored here), forwards library lists to their
 *     callbacks once an instance exists (cfg_bind_library), and hands out wrapped lists for a menu: same items, the
 *     aggregator's callbacks (lock check, origin, dirty, generation);
 *   - env and command-line values are locked: never written to the ini, the ini's own value survives a save;
 *   - writes the ini with sections ([video], [game], ...), unknown sections and keys kept verbatim, at the UI's close,
 *     at quit (cfg_shutdown) and at most every 2 s while a UI stays open (cfg_tick): temp file, then rename;
 *   - prints --list-settings (cfg_list_settings) with no window, device or instance.
 *
 * Threads: every call may come from any thread; one internal lock. Lock order (design 2.6 rule 6): a menu's lock, then
 * this lock, then a library's own. No hook is called with the lock held except CfgPort.changed (documented there).
 *
 * The flat API (section "flat API" below) is for consumers outside the overlay menu: an Android native settings drawer
 * through JNI, a launcher, a test. Plain C, caller-owned buffers, keys as strings. Setting keys ("section.key", for
 * example "video.resolution", "audio.volume") are STABLE: they are the ini's own names and do not change between
 * releases (a renamed library key is read from a saved ini through config.c's migration rows, and only
 * there), so a UI may use them as translation-resource ids
 * ("settings_video_resolution_label"). Labels and help in the tables are English fall-backs. A native UI calls the same
 * open / close events the overlay uses (cfg_ui_event: the port pauses and masks game input on OPENED, saves on CLOSED).
 * SPDX-License-Identifier: MIT */
#ifndef SETDESC_CONFIG_H_V1
#define SETDESC_CONFIG_H_V1
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "settings_desc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_MAX_LISTS 16u
#define CFG_MAX_ITEMS 512u
#define CFG_TEXT_SIZE 256u           /* a stored text value (STRING, DYNENUM name), NUL included */

/* An old name that becomes a new one. Env rows: old = "OLDNAME_FONT", new_name = "MYGAME_FONT" (exact names), or a
 * prefix row (old = "OLDNAME", new_name = "MYGAME", prefix = 1): every OLDNAME_<X> becomes MYGAME_<X>. Ini rows: old key
 * (flat or "section.key") read as new_name ("section.key"); map = "1=fps,0=off" rewrites values ("" / NULL: as is). */
typedef struct CfgAlias {
    const char *old_name, *new_name;
    uint32_t prefix;
    const char *map;
} CfgAlias;

typedef struct CfgPage {
    const char *id;                  /* "display" */
    const char *title;               /* "Display" */
    uint32_t max_audience;           /* SETDESC_AUD_*: rows above it go to the page's Advanced sub-list */
} CfgPage;

/* A port default (origin PORT): "section.key" = text, applied when the port asks (cfg_port_default) */
typedef struct CfgPortDefault { const char *key, *text; } CfgPortDefault;

typedef struct CfgPort {
    uint32_t size;                   /* sizeof(CfgPort) */
    const char *prefix;              /* the port's env prefix without '_': "MYGAME" */
    const char *ini_name;            /* "mygame.ini" (relative: the data root) */
    const char *ini_env;             /* env name of another ini path ("MYGAME_SETTINGS"); NULL: none */
    const char *const *old_ini_names;/* read when ini_name is missing (and ini_env unset); written never */
    uint32_t old_ini_count;
    const char *header;              /* the first comment line of a written ini (without "# ") */
    const CfgAlias *ini_aliases; uint32_t ini_alias_count;
    const CfgPage *pages; uint32_t page_count;      /* the port's page order */
    const char *const *menu_hidden; uint32_t menu_hidden_count;   /* "section.key" rows a menu wrap hides (bound
                                                     elsewhere, for example the legacy library Controls rows) */
    /* optional hooks */
    void (*changed)(void *user, const SetdescList *list, uint32_t id);  /* a value changed (any origin but the start):
                                                     called after the lock is released; the port mirrors it */
    void (*ui)(void *user, uint32_t ev);            /* CFG_UI_OPENED / _CLOSED: pause / mask input, resume */
    int  (*extra_load)(void *user, const char *section, const char *key, const char *val);  /* a key no item owns:
                                                     1 = taken (repeated keys: mod_off, bind_pad_*); section "" = flat */
    void (*extra_save)(void *user, const char *section, FILE *f);   /* write those keys under their section */
    const char *const *extra_sections; uint32_t extra_section_count; /* sections extra_save writes that no list owns */
    void *user;
    /* values written in another form than the item's own text, for older binaries that read the same file: old_name =
     * "section.key", map = "text=written,..." ("=auto": an empty text written as auto); new_name unused. A written
     * form must read back as the same value (an ENUM's text matches without case; a library parses its own forms). */
    const CfgAlias *ini_write_maps; uint32_t ini_write_map_count;
} CfgPort;

/* Origins as settings_desc.h (SETDESC_ORIGIN_*). UI events: */
#define CFG_UI_OPENED 1u
#define CFG_UI_CLOSED 2u

/* ---- set-up (in this order) */
/* a list: a library's static list (callbacks NULL, values come from the library after cfg_bind_library) or a port
 * list (callbacks NULL; stored here; port_owned = 1). Before cfg_resolve. Returns 0, or -1 (full, bad size/version:
 * skipped with one log line). */
int cfg_add_list(const SetdescList *list, int port_owned);
/* duplicate keys in a section, duplicate env suffixes across lists, items without a page: 0 = clean, else the number
 * of problems (each printed to f, NULL: stderr). cfg_resolve runs it too. */
int cfg_check(FILE *f);
/* resolve everything: defaults, port defaults, the ini, env, argv ("--set section.key=value", repeated). Once. */
int cfg_resolve(const CfgPort *port, const CfgPortDefault *defs, uint32_t ndefs, int argc, char **argv);
/* a library's instance list (with callbacks) for the static list given to cfg_add_list (matched by owner + section):
 * the resolved values go in with their origins (set_text; refusals logged). Returns the wrapped list for a menu, or
 * NULL. */
const SetdescList *cfg_bind_library(const SetdescList *instance);
/* the wrapped list of the i-th list (port lists: after cfg_resolve; library lists: after cfg_bind_library), else NULL */
const SetdescList *cfg_wrapped(uint32_t i);
uint32_t cfg_list_count(void);

/* ---- the port's own reads (any thread; cheap). Keys "section.key". Unknown key: the def given / NULL. */
int32_t cfg_int(const char *key, int32_t def);
/* the value's text (ini form) into buf; returns buf, or NULL when the key is unknown */
const char *cfg_text(const char *key, char *buf, uint32_t n);
/* an item by its env suffix ("WINDOW"): its text when set by ini, env or command line (not a default), else NULL.
 * Before cfg_resolve: getenv(<prefix>_<X>). The returned pointer stays valid until that item changes. */
const char *cfg_env(const char *suffix);
/* 1 when some item has this env suffix (a knob the tables know) */
int cfg_env_known(const char *suffix);
uint32_t cfg_origin(const char *key);   /* SETDESC_ORIGIN_* */
/* the env name that set a locked item ("MYGAME_PRESENT"), or "" */
const char *cfg_locked_by(const char *key);
/* the port's full env names (<P>_<X>, and <P>_VK_<X> for VK-flagged items) of every list: out[0..cap-1], returns the
 * count. Strings are static. (For gfx-host's "port names" list.) */
uint32_t cfg_env_names(const char **out, uint32_t cap, int port_lists_only);

/* ---- saving */
void cfg_mark_dirty(void);           /* a value changed outside the lists (the port's bindings, mods) */
int  cfg_save_now(void);             /* write now if dirty: 0 ok / not dirty, -1 failed (logged once) */
void cfg_tick(uint64_t now_ms);      /* while a UI is open: write when dirty and 2 s since the last write */
void cfg_ui_event(uint32_t ev);      /* CFG_UI_OPENED / _CLOSED (overlay or native UI): the port's ui hook; CLOSED saves */
void cfg_shutdown(void);             /* quit: save if dirty */
void cfg_set_clock(uint64_t (*now_ms)(void));   /* tests: the debounce clock (default: CLOCK_MONOTONIC) */
const char *cfg_ini_path(void);

/* ---- --list-settings: every item, its effective value, origin, env names and flags. Returns 0. */
int cfg_list_settings(FILE *f);
/* the effective settings, one log line each, for items not at their default (or all with all = 1) */
void cfg_log_effective(FILE *f, int all);

/* ---- the flat API (Android-ready; also the test consumer's). Returns 0 or SETDESC_E_* unless noted. */
typedef struct CfgItemInfo {
    uint32_t size;                   /* in: sizeof(CfgItemInfo) */
    uint32_t type, flags, audience, order;
    int32_t min, max, step, def, scale;
    uint32_t choice_count;           /* ENUM: fixed; DYNENUM: as listed now (cfg_choice) */
    char key[96];                    /* "section.key": stable, a translation-resource id */
    char label[32], page[32], unit[16];
    char help[160];
} CfgItemInfo;
typedef struct CfgItemState {
    uint32_t size;                   /* in: sizeof(CfgItemState) */
    uint32_t origin, locked, restart, pending, hidden;   /* restart: applies at the next start (flag) */
    char locked_by[64];              /* the env name, "--set", or "" */
} CfgItemState;

uint32_t cfg_page_count(void);                                          /* pages in the port's order, then others */
int32_t  cfg_page_at(uint32_t i, char *id, uint32_t idn, char *title, uint32_t tn, uint32_t *max_audience);
uint32_t cfg_page_item_count(const char *page);                         /* items on it, by order */
int32_t  cfg_page_item_key(const char *page, uint32_t i, char *key, uint32_t n);
int32_t  cfg_item_info(const char *key, CfgItemInfo *out);
int32_t  cfg_item_state(const char *key, CfgItemState *out);
/* choice i (ENUM fixed, DYNENUM asked now): value, label, text (the saved form) */
int32_t  cfg_choice(const char *key, uint32_t i, int32_t *value, char *label, uint32_t ln, char *text, uint32_t tn);
int32_t  cfg_get(const char *key, int32_t *v);
int32_t  cfg_set(const char *key, int32_t v);                           /* origin MENU */
int32_t  cfg_get_text(const char *key, char *buf, uint32_t n);          /* returns the length needed, or E_* */
int32_t  cfg_set_text(const char *key, const char *text);               /* origin MENU */
/* changes whenever a value, a choice list, availability or the list set changed (poll it to refresh a UI) */
uint32_t cfg_generation(void);

/* tests: forget everything (lists, values, port) */
void cfg_reset_for_tests(void);

#ifdef __cplusplus
}
#endif
#endif
