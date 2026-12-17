// nxglue_gamedata.h: the game-data plug-in ABI (nxglue SDK; sys-host CONTRACTS 4.15, framework CONTRACTS s5).
// A plug-in is a shared library that hands nxglue the bytes of one game's RomFS image from a game file nxglue itself
// does not read. nxglue lays the image's files out (with mods and overlays on top) and serves the game from it.
// Self-contained: this header needs only <stdint.h> and <stddef.h> and may be copied into a plug-in's own repo
// (keep its SHA-256 beside it). C only, fixed-width types, UTF-8 paths.
//
// Rules of the boundary:
// - The only exported symbol is nxglue_gamedata_plugin_v1. The host calls it with its own ABI major/minor; the
//   plug-in returns its table, or NULL when it needs a newer host. The host refuses a table whose abi_major differs
//   or whose size is below the minor-0 size, and reads later fields only when size covers them.
// - The plug-in opens its own files from the paths it is given. No FILE *, fd, allocator or C++ object crosses.
// - Everything the plug-in returns stays plug-in-owned until the matching close.
// - The plug-in writes no file. A plug-in that wants a local index (a file table, a seek / extent table, anything
//   that saves a scan at the next open) gives its bytes to NxgdOpen.index->save; the host stores them under the
//   game's data root, keyed by the game file(s) and the plug-in, and offers them back at the next open through
//   NxgdOpen.index->load when nothing changed. No callbacks into the host other than log and index.
// - image_read may be called from any thread, concurrently. Everything else is called from one thread at a time.
// - No key material ever crosses: options carry what the description file says (paths, switches), nothing else.
// SPDX-License-Identifier: MIT
#ifndef NXGLUE_GAMEDATA_H
#define NXGLUE_GAMEDATA_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NXGLUE_GAMEDATA_ABI_MAJOR 1u   // a break: a new entry symbol, nxglue_gamedata_plugin_v2
#define NXGLUE_GAMEDATA_ABI_MINOR 1u   // additive: new fields at the end of size-gated structs
                                       // 1.1: NxgdInfo.need_*, NxgdVariant + variants(), the data_root= option

#if defined(_WIN32)
#  define NXGD_EXPORT __declspec(dllexport)
#else
#  define NXGD_EXPORT __attribute__((visibility("default")))
#endif

typedef struct NxgdSet NxgdSet;       // an opened game (base, + update when given): plug-in-owned
typedef struct NxgdImage NxgdImage;   // one RomFS image of it: plug-in-owned

enum { NXGD_KIND_UNKNOWN = 0, NXGD_KIND_BASE = 1, NXGD_KIND_UPDATE = 2, NXGD_KIND_ADDON = 3 };
#define NXGD_IMAGE_PROGRAM 0u          // the game's RomFS (the update applied when one was given)
#define NXGD_IMAGE_ADDON 0x10000u      // + index: an add-on's image (not served by hosts of ABI 1.0)

typedef struct NxgdInfo {
    uint32_t size, kind;               // sizeof(NxgdInfo) as the host made it; NXGD_KIND_*
    uint64_t title_id;                 // 0 unknown
    uint8_t build_id[32];              // of the main code file
    uint32_t has_build_id;
    uint32_t version;                  // the game's version number (0 unknown)
    char display_version[32];
    // 1.1 (written only when size covers them). probe -1 because a file the plug-in needs is missing (not damaged,
    // not wrong): the [options] key that names it ("keys") and what to ask the player for, in plain words. "" else.
    char need_option[32];
    char need_label[64];
} NxgdInfo;

// 1.1: one way the plug-in can serve the game in a game file (+ update files): the game alone, or with one update.
// A game file may hold an update itself (one file with the game and its update): such a variant has update NULL.
typedef struct NxgdVariant {
    uint32_t size, kind;               // sizeof(NxgdVariant) as the plug-in made it; NXGD_KIND_BASE: the game alone,
                                       // NXGD_KIND_UPDATE: the game with an update applied
    uint64_t title_id;                 // the game's
    uint32_t version;                  // the version number of the code that runs (0: the game alone)
    uint32_t has_build_id;
    uint8_t build_id[32];              // of that code's main file
    char display_version[32];
    const char *update;                // NULL: no separate file, else one of the update paths given (the same pointer)
    const char *const *options;        // NULL-ended "key=value": the host adds them to [options] to open exactly this
                                       // variant again (plug-in-owned, valid during the callback; paths, never keys)
} NxgdVariant;

// Host options (1.1): a host of minor >= 1 puts "data_root=<the game's data root>" before the description file's
// own options, in probe, open and variants.

// The host's index store for this open (NULL in NxgdOpen: none; the plug-in then scans at every open).
// load: the bytes last saved with this format for exactly these game files and this plug-in name + version, if any
//       (1: *data / *size set, host-owned, valid until open returns; 0: none or stale; the host checked their hash).
// save: store bytes for the next open (0 ok, -1 not stored: a read-only data root, no space; not an error).
//       The host writes a new file and renames it into place, so a run that starts at the same time sees the old
//       index or the new one, never a part. format is the plug-in's own layout number (a change = a rebuild).
typedef struct NxgdIndexStore {
    uint32_t size, reserved;           // sizeof(NxgdIndexStore)
    void *ctx;
    int (*load)(void *ctx, uint32_t format, const void **data, uint64_t *size);
    int (*save)(void *ctx, uint32_t format, const void *data, uint64_t size);
} NxgdIndexStore;

typedef struct NxgdOpen {
    uint32_t size, reserved;           // sizeof(NxgdOpen) as the host made it
    const char *base;                  // UTF-8 path of the game file the player picked
    const char *update;                // UTF-8 path or NULL
    const char *const *options;        // NULL-ended "key=value" strings from the description file, verbatim
    void (*log)(void *ctx, const char *line);   // one line, no newline (may be NULL)
    void *log_ctx;
    const NxgdIndexStore *index;       // may be NULL
} NxgdOpen;

typedef struct NxgdPlugin {
    uint32_t abi_major, abi_minor, size, reserved;   // NXGLUE_GAMEDATA_ABI_*, sizeof(NxgdPlugin)
    const char *name;                  // [a-z0-9_-]{1,32}: the <name> of "source = plugin:<name>"
    const char *version, *licence;     // shown in the log and on the setup page
    // 1: this file is mine (info filled when not NULL), 0: not mine, -1: mine but unusable (why: one line for the player)
    int (*probe)(const char *path, const char *const *options, NxgdInfo *info, char *why, size_t why_size);
    NxgdSet *(*open)(const NxgdOpen *o, char *why, size_t why_size);
    void (*close)(NxgdSet *s);
    int (*info)(NxgdSet *s, NxgdInfo *info);         // 0 ok, -1 (may be NULL)
    // the code files (small; the host copies them to <data root>/exefs/ at setup). NULL / 0: none.
    int (*code_count)(NxgdSet *s);
    int (*code_stat)(NxgdSet *s, int i, const char **name, uint64_t *size);
    int64_t (*code_read)(NxgdSet *s, int i, void *dst, uint64_t n, uint64_t off);
    // images: the bytes of a RomFS image as the game would read them
    NxgdImage *(*image_open)(NxgdSet *s, uint32_t which, char *why, size_t why_size);
    uint64_t (*image_size)(NxgdImage *im);
    // n bytes at off (fewer only at the end): bytes read, -1 error. Any thread, concurrent calls.
    int64_t (*image_read)(NxgdImage *im, void *dst, uint64_t n, uint64_t off);
    // the decode unit holding off (a compressed frame, a cipher block run): its length, 0 = byte-addressable.
    // The host sizes its block cache by the unit at offset 0. May be NULL (byte-addressable).
    uint32_t (*image_unit)(NxgdImage *im, uint64_t off, uint64_t *start, uint64_t *len);
    void (*image_close)(NxgdImage *im);
    // ---- 1.1 (read only when size covers it; may be NULL)
    // Every variant of the game in base with the given update files (NULL-ended, may be NULL); cb once per variant,
    // newest first, on a tie the one needing no separate file first. Returns the count, -1: why set (as open).
    int (*variants)(const char *base, const char *const *updates, const char *const *options,
                    void (*cb)(void *ctx, const NxgdVariant *v), void *ctx, char *why, size_t why_size);
} NxgdPlugin;

// The only exported symbol. NULL: the plug-in can't serve this host version.
typedef const NxgdPlugin *(*NxgdEntryV1)(uint32_t host_major, uint32_t host_minor);
#define NXGD_ENTRY_V1 "nxglue_gamedata_plugin_v1"
NXGD_EXPORT const NxgdPlugin *nxglue_gamedata_plugin_v1(uint32_t host_major, uint32_t host_minor);

// The size of the minor-0 table (the host refuses a smaller one).
#define NXGD_PLUGIN_SIZE_V1_0 (offsetof(NxgdPlugin, image_close) + sizeof(void (*)(NxgdImage *)))
#define NXGD_PLUGIN_SIZE_V1_1 (offsetof(NxgdPlugin, variants) + sizeof(void *))
#define NXGD_INFO_SIZE_V1_0 offsetof(NxgdInfo, need_option)

#ifdef __cplusplus
}
#endif
#endif
