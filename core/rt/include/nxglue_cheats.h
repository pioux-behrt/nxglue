// nxglue_cheats.h: built-in cheats and difficulty-style rows from a per-game, hand-written table (core/rt CONTRACTS 13).
//
// The table (`cheats.tsv`, top-level CONTRACTS section 5) is port data in the port repo, keyed by game build ID and
// never taken from a dump. The library reads it, makes one settings list for the menu (owner "port", section
// "cheats" or the table's `#section`; each row on the page its table names), applies the rows (write rows: an optional
// off value, written once when switched off), and switches the address rows off when the
// running build is not one the table was made for (one log line and the note from nxrt_cheats_note()).
// No port names, no game names: everything game-specific is in the table and the port's callbacks.
// Hot path: nxrt_cheat_get is an array load; nxrt_cheats_tick is one load when no write row is on.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// nxrt_cheat_handle / nxrt_cheat_get are exported from the app (the game code library's patch rows read a row directly)
#if defined(__GNUC__) && !defined(_WIN32)
#define NXRT_CHEATS_EXPORT __attribute__((visibility("default")))
#else
#define NXRT_CHEATS_EXPORT
#endif

struct SetdescList;   // settings_desc.h (shared/settings): the port's config code already includes it

#define NXRT_CHEATS_MAX_ROWS    64u
#define NXRT_CHEATS_MAX_BUILDS   8u
#define NXRT_CHEATS_MAX_BYTES   65536u   // a larger table is refused
#define NXRT_CHEATS_ID_MAX      31u      // row id (the ini key): [a-z0-9_], at most 31 characters
#define NXRT_CHEATS_MAX_TARGETS  4u      // targets of one write row (`;` between them)

// nxrt_cheats_load / nxrt_cheats_parse results
#define NXRT_CHEATS_OK          0
#define NXRT_CHEATS_NONE        1        // no table: path NULL, "" or "none", or the file does not exist (no list)
#define NXRT_CHEATS_E_PARSE    -2        // a bad row: one log line names the line and column; nothing loaded
#define NXRT_CHEATS_E_FULL     -3        // more than NXRT_CHEATS_MAX_ROWS rows or NXRT_CHEATS_MAX_BUILDS build lines
#define NXRT_CHEATS_E_SIZE     -4        // larger than NXRT_CHEATS_MAX_BYTES
#define NXRT_CHEATS_E_IO       -5        // the file exists but could not be read
#define NXRT_CHEATS_E_ARG      -6        // port NULL or its size too small

// What the port gives the library. Size-prefixed: fields appended later read as 0 / NULL from an older port.
typedef struct NxrtCheatPort {
    uint32_t size;                                       // sizeof(NxrtCheatPort)
    uint32_t reserved0;                                  // 0
    void *ctx;                                           // handed to every callback
    const uint8_t *build_id;                             // the running main module's build ID (NxrtModule.build_id)
    uint32_t build_id_len;                               // bytes at build_id (at least 8 for a match; 0: no ID known)
    uint32_t reserved1;                                  // 0
    uint64_t main_base;                                  // `module.main` in write rows: the main module's load address
    uint64_t (*anchor)(void *ctx, const char *name);     // `anchor.<name>`: a guest address, or 0 (row skipped this frame)
    int64_t  (*value)(void *ctx, const char *name);      // `=<name>` values (max health ...)
    void     (*apply)(void *ctx, uint32_t id, int32_t v);// `call` rows on every set (ini load included) and actions
    int      (*in_play)(void *ctx);                      // write rows run only while this returns 1; NULL: always
} NxrtCheatPort;

int32_t nxrt_cheats_load(const char *path, const NxrtCheatPort *port);      // reads the file, then as _parse
// The same text again with a new port (the port entry: settings init, then kernel ready) keeps the rows, the list and
// the stored values and only re-evaluates the build-ID gate (CONTRACTS 13 r6); other text replaces the table.
int32_t nxrt_cheats_parse(const char *text, size_t len, const NxrtCheatPort *port, const char *name); // name: for logs
void    nxrt_cheats_unload(void);                        // drops the table (the list pointer becomes invalid)
const struct SetdescList *nxrt_cheats_list(void);        // NULL with no table; hand it to the port's settings aggregator
uint32_t nxrt_cheats_count(void);                        // rows loaded
const char *nxrt_cheats_note(void);                      // "" or "Cheats need game build <id>" (address rows locked)
NXRT_CHEATS_EXPORT int32_t nxrt_cheat_handle(const char *id);               // the row's handle (= its SetdescItem.id), -1 unknown
NXRT_CHEATS_EXPORT int32_t nxrt_cheat_get(int32_t handle);                  // the value in effect (0 if gated off or unknown); any thread
// Locks one row for this table load (SHAPE text-crawl: a library driver whose site was not found): the menu shows
// it locked with note (static; NULL: a generic note) in its description panel, nxrt_cheat_get answers 0, a write row
// stops; the ini value is kept. Lasts until the table is unloaded or replaced (a parse of the same text keeps it).
void    nxrt_cheat_lock(int32_t handle, const char *note);
void    nxrt_cheats_tick(void);                          // once per game frame on the game thread: the write rows

#ifdef __cplusplus
}
#endif
