/* settings_desc.h: the shared settings-descriptor contract, version 1 (prefix Setdesc / SETDESC_).
 *
 * One library (gfx-host, input-host, sys-host, net-host) or the port publishes its settings as lists of items: pure
 * data (key, label, page, type, range or choices, default, flags, audience) plus one set of callbacks per list (get,
 * set, text forms, state, dynamic choices). The port's config code aggregates every list (defaults -> ini -> env ->
 * command line), writes the ini and feeds the menu. Contract text: gfx-host docs/CONTRACTS.md section 1.20.
 *
 * One copy: this file, in the framework's shared/settings (framework CONTRACTS.md 5). Every library, core part and port
 * reads it from there (the SDK bundle: include/settings/); no library carries a copy. Libraries never include each other.
 *
 * Rules kept by this file (do not break them in an edit):
 *  - types, constants and macros only: nothing to link; no includes beyond <stdint.h>, <stddef.h> and nxglue_abi.h (macros only);
 *  - structs hold fixed-width integers, pointers and char arrays only (no long, bool, enum or bit-field), so LP64,
 *    ILP32 and LLP64 hosts lay them out the same way up to the pointer size;
 *  - an include guard keyed on the major version, not #pragma once: a port's translation unit may see several
 *    byte-identical copies from different paths;
 *  - a minor step only appends fields (at the end of a struct) or adds type / flag / origin values; a field that
 *    changes meaning or moves is a major step: NXGLUE_ABI moves (a real break) and a new guard name.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef SETTINGS_DESC_H_V1
#define SETTINGS_DESC_H_V1

#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   /* SetdescList.version: NXGLUE_ABI, the one library version (S2L F2) */

#ifdef __cplusplus
extern "C" {
#endif


/* types (SetdescItem.type) */
#define SETDESC_BOOL     1u           /* 0 / 1; text "0" / "1" */
#define SETDESC_INT      2u           /* min..max by step; text form is the number divided by scale */
#define SETDESC_ENUM     3u           /* fixed choices; text form is the choice's text */
#define SETDESC_DYNENUM  4u           /* choices asked at run time (GPU, audio device, pad); saved by name */
#define SETDESC_STRING   5u           /* free text (a path); read-only in the menu unless SETDESC_F_TEXT_EDIT */
#define SETDESC_ACTION   6u           /* no value: set(id, 1) runs it (Test vibration, Recentre, Quit) */
#define SETDESC_TYPE_LAST_V1 6u       /* a consumer shows a type above its own last one read-only, as text */

/* flags (SetdescItem.flags); a consumer ignores bits it does not know */
#define SETDESC_F_RESTART      (1u << 0)  /* takes effect at the next start */
#define SETDESC_F_NO_PERSIST   (1u << 1)  /* never written to the ini (actions, "Apply to:" selectors) */
#define SETDESC_F_LEGACY_FLAT  (1u << 2)  /* the key existed in v0.2.1 flat ini files: accepted outside its section */
#define SETDESC_F_PORT_DEFAULT (1u << 3)  /* a port may ship its own default (gfx-host's PORT origin rule) */
#define SETDESC_F_VK_ALIAS     (1u << 4)  /* gfx-host only: the port-prefixed env name is P_VK_<X> */
#define SETDESC_F_BENCH_FIXED  (1u << 5)  /* benches pin it; --list-settings marks it */
#define SETDESC_F_REBUILD      (1u << 6)  /* minor step (gfx-host r45): takes effect at the next start after the port
                                           * rebuilds its game code; always set together with SETDESC_F_RESTART (a
                                           * consumer that does not know this bit still treats the item as restart) */
#define SETDESC_F_SETUP        (1u << 7)  /* minor step (setup flag, 11-18): also shown on the first-launch setup
                                           * options page (it changes what is built, how long it takes or its disk
                                           * use, or needs a restart before the first boot); sys-host setup engine */
#define SETDESC_F_RAW_ENV      (1u << 8)  /* minor step: a NO_PERSIST string item whose environment value is
                                           * handed out whole by the aggregator (config.c cfg_env), not cut to the 256-byte
                                           * text store: scripted input routes are 1-16 KB. Menu, ini and --list-settings
                                           * see the stored (cut) text; a consumer that does not know the bit loses only
                                           * the long value, as before */
#define SETDESC_F_TEXT_EDIT    (1u << 9)  /* minor step (player name, 12-06): a STRING item the menu edits with the
                                           * on-screen keyboard (A opens it on the current text; OK is set_text with
                                           * ORIGIN_MENU); max = the most characters it takes (0: 64). A consumer
                                           * that does not know the bit shows it read-only, as before */
#define SETDESC_F_ENV_NXGLUE   (1u << 10) /* minor step (S2L F1, one env prefix): the item's environment name is NXGLUE_<X>
                                           * (players and launchers), with no module or port spelling; the other items keep
                                           * <LIB>_<X> and the port name P_<X>. A consumer that does not know the bit names
                                           * the item <LIB>_<X>, which nothing reads */
#define SETDESC_F_KNOWN_V1     0x7ffu     /* the v1 flag bits: a producer sets no other bit */

/* audience (SetdescItem.audience) */
#define SETDESC_AUD_PLAYER   1u
#define SETDESC_AUD_ADVANCED 2u
#define SETDESC_AUD_DEBUG    3u

/* origins, lowest to highest precedence (SetdescState.origin; the origin argument of set / set_text) */
#define SETDESC_ORIGIN_DEFAULT 0u
#define SETDESC_ORIGIN_PORT    1u
#define SETDESC_ORIGIN_INI     2u
#define SETDESC_ORIGIN_MENU    3u     /* same rank as INI: it is what the ini will hold after the save */
#define SETDESC_ORIGIN_ENV     4u
#define SETDESC_ORIGIN_CLI     5u

/* text limits (bytes, without the terminating NUL) */
#define SETDESC_LABEL_MAX        26u  /* SetdescItem.label: printable ASCII */
#define SETDESC_CHOICE_LABEL_MAX 16u  /* SetdescChoice.label: printable ASCII */
#define SETDESC_DYN_LABEL_SIZE   48u  /* SetdescDynChoice.label array size, NUL included */
#define SETDESC_DYN_TEXT_SIZE   160u  /* SetdescDynChoice.text array size, NUL included */

/* A fixed choice of an ENUM item. Not size-prefixed: its layout is fixed for the whole of major version 1. */
typedef struct SetdescChoice {
    int32_t     value;
    const char *label;                /* shown, at most 16 characters, printable ASCII */
    const char *text;                 /* ini / env form: "mailbox", "l3_r3_hold" */
} SetdescChoice;

/* One setting. An array of items is walked by SetdescList.item_stride, never by index (SETDESC_ITEM_AT). */
typedef struct SetdescItem {
    uint32_t size;                    /* the producer's sizeof(SetdescItem) */
    uint32_t id;                      /* stable within the list; handed to the callbacks */
    uint32_t type, flags, audience;
    uint32_t order;                   /* sort hint inside the page */
    const char *key;                  /* ini key: lower_snake, unique within the list's section */
    const char *env;                  /* env suffix X: the library name is <LIB>_<X>, the port alias P_<X> (SETDESC_F_ENV_NXGLUE: NXGLUE_<X> alone); NULL: none */
    const char *label;                /* at most 26 characters, printable ASCII */
    const char *page;                 /* page id: "display", "controls", "audio", "system", "debug", ... */
    const char *help;                 /* one line, for --list-settings and SETTINGS.md */
    const char *unit;                 /* INT: "%", " ms"; NULL: none */
    int32_t min, max, step, def;      /* INT; def also for BOOL and ENUM */
    int32_t scale;                    /* INT text form: value / scale ("0.80" for 80 with scale 100); 0 or 1: integer */
    const SetdescChoice *choices;     /* ENUM */
    uint32_t choice_count;
    const char *def_text;             /* STRING and DYNENUM default ("" = "system default" / "auto") */
    /* minor step (menu redesign stage 1, 11-28; settings format columns player_help, cost, section): read these only
     * when SETDESC_HAS(it, field); a v1-size producer has none of them */
    const char *player_help;          /* the player's text for the menu's description panel (at most 240 printable
                                         ASCII characters); NULL: none (the menu falls back to help) */
    const char *cost;                 /* performance cost hint "gpu:N,cpu:N,vram:N" (N 0..3: none, low, medium, high
                                         on mobile GPUs), then an optional ";<note>"; NULL: not measured */
    const char *section;              /* section id inside the page ("screen", "image"): the menu's section header;
                                         NULL: none */
} SetdescItem;

/* What a row shows besides its value. The library fills locked, pending and available; the aggregator's wrapper
 * fills origin and ORs in its env / command-line lock. */
typedef struct SetdescState {
    uint32_t size;                    /* in: the caller's sizeof(SetdescState); the callee writes at most that much */
    uint32_t origin;                  /* SETDESC_ORIGIN_* of the stored value (filled by the aggregator) */
    uint32_t locked;                  /* 1: cannot be changed now */
    uint32_t pending;                 /* 1: the stored value differs from the one in effect (restart-only, or not applied yet) */
    uint32_t available;               /* 0: hide the row (no pointer on this port, one GPU, feature absent) */
    uint32_t reserved;                /* 0 */
} SetdescState;

/* One run-time choice of a DYNENUM item, in caller-owned storage: no lifetime questions. Not size-prefixed: its
 * layout is fixed for the whole of major version 1. */
typedef struct SetdescDynChoice {
    int32_t value;
    char    label[SETDESC_DYN_LABEL_SIZE];   /* UTF-8 allowed here (device names); the menu shows what its font has */
    char    text[SETDESC_DYN_TEXT_SIZE];     /* the saved form: the device's full name */
} SetdescDynChoice;

/* One list: one ini section (or one variant of it) of one owner. The static list (no instance) has ctx and every
 * callback NULL; the instance list has the same items and the callbacks. */
typedef struct SetdescList {
    uint32_t size, version;           /* sizeof(SetdescList), NXGLUE_ABI, both the producer's */
    const char *owner;                /* "gfxhost", "inputhost", "syshost", "nethost", "port" */
    const char *section;              /* ini section: "video", "input", "audio", "system", "net", "game" */
    const char *variant;              /* NULL, or a sub-section ("pad.serial:ABCD"): per-controller profile lists */
    const SetdescItem *items;
    uint32_t count, item_stride;      /* item_stride = the producer's sizeof(SetdescItem): walk by stride, not by index */
    void *ctx;                        /* the instance; NULL in the static (no-instance) list */
    int32_t (*get)(void *ctx, uint32_t id, int32_t *v);
    int32_t (*set)(void *ctx, uint32_t id, int32_t v, uint32_t origin);
    int32_t (*get_text)(void *ctx, uint32_t id, char *buf, uint32_t n);          /* returns the length needed */
    int32_t (*set_text)(void *ctx, uint32_t id, const char *text, uint32_t origin);
    int32_t (*state)(void *ctx, uint32_t id, SetdescState *out);
    int32_t (*choices)(void *ctx, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n);
    uint32_t (*generation)(void *ctx);  /* changes when choices, availability or the list set changed */
} SetdescList;

/* results */
#define SETDESC_OK         0
#define SETDESC_PENDING    1          /* stored; applied later by the owning thread, or at restart */
#define SETDESC_E_INVALID -1          /* unknown id, NULL, wrong type */
#define SETDESC_E_RANGE   -2          /* out of range or not a choice: nothing changed */
#define SETDESC_E_LOCKED  -3

/* The v1 sizes: a list, item or state smaller than these is rejected. (Each struct ends on a pointer or a 32-bit
 * field after which nothing pads, so the end of its last v1 field is its v1 sizeof on every data model.) */
#define SETDESC_ITEM_V1_SIZE  ((uint32_t)(offsetof(SetdescItem, def_text) + sizeof(const char *)))
#define SETDESC_LIST_V1_SIZE  ((uint32_t)(offsetof(SetdescList, generation) + sizeof(uint32_t (*)(void *))))
#define SETDESC_STATE_V1_SIZE ((uint32_t)(offsetof(SetdescState, reserved) + sizeof(uint32_t)))

/* SETDESC_HAS(p, field): the producer's struct at p (size-prefixed) is long enough to hold field. Read a field
 * appended after v1 only when this holds. */
#define SETDESC_HAS(p, field) \
    ((size_t)((const char *)&(p)->field - (const char *)(p)) + sizeof((p)->field) <= (size_t)(p)->size)

/* SETDESC_ITEM_AT(list, i): item i of a list, stepping by the producer's stride. */
#define SETDESC_ITEM_AT(list, i) \
    ((const SetdescItem *)(const void *)((const char *)(list)->items + (size_t)(i) * (size_t)(list)->item_stride))

#ifdef __cplusplus
}
#endif

#endif /* SETTINGS_DESC_H_V1 */
