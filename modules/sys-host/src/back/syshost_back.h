// src/back/syshost_back.h: the back end's internal interface (syshost__back_*). SPDX-License-Identifier: MIT
//
// SEAM RULE (CONTRACTS section 5, `make seam-check`): everything under src/back/ compiles with only src/back/ on the
// include path (no include/, no src/front/) and contains none of the words in tools/deny-words.txt (console service
// names, SDK prefixes, IPC shapes). It knows about clocks, audio sinks, files and fonts as a desktop OS sees them.
// The interface is internal and may change freely until a second front end needs it (design section 0).
#ifndef SYSHOST_BACK_H
#define SYSHOST_BACK_H
#include <stddef.h>
#include <stdint.h>

// ---- clock and timers
typedef struct SyshostBackClock {
    void *ctx;
    uint64_t (*monotonic_ns)(void *ctx);
    int64_t (*wall_s)(void *ctx);                              // seconds since 1970-01-01 UTC
    // sleep until monotonic_ns() >= deadline_ns (a fake clock advances itself instead of sleeping)
    void (*sleep_until)(void *ctx, uint64_t deadline_ns);
    // Periodic timers: the library's own threads (an audio renderer's frame tick) are timers, so a fake clock can run
    // them deterministically. fn runs on a back-end thread named `name` (the real clock: one thread per timer, absolute
    // deadlines, no drift) or inside the fake clock's advance. Returns a timer id, 0 = failure.
    uint32_t (*timer_start)(void *ctx, const char *name, uint64_t period_ns, void (*fn)(void *user), void *user);
    void (*timer_stop)(void *ctx, uint32_t id);                // waits until fn is not running; fn never runs after it
} SyshostBackClock;
const SyshostBackClock *syshost__back_clock_posix(void);
// The display's vsync timer (front/svc_core.c): the posix clock runs it as the library's vsync thread (bench uncap).
#define HH_VSYNC_TIMER_NAME "hh-vsync"
// The front end hands the clock the platform's realtime marking and clock for that timer (the back end cannot include the
// platform layer: seam rule). No hooks (the default): the timer waits on the clock's own monotonic time.
typedef struct SyshostBackRealtimeHooks {
    void (*mark)(void);                                        // called once on the timer thread before the first wait
    uint64_t (*now_ns)(void);
    void (*sleep_until_ns)(uint64_t deadline_ns);
} SyshostBackRealtimeHooks;
void syshost__back_set_realtime_hooks(const SyshostBackRealtimeHooks *h);

// ---- audio sink: output streams of interleaved float frames at a fixed rate
#define SYSHOST_BACK_SINK_NO_QUEUE 0xFFFFFFFFu                 // queued(): no device queue: the caller paces in real time
typedef struct SyshostBackSink {
    void *ctx;
    void *(*open)(void *ctx, const char *who, uint32_t rate, uint32_t channels);   // a stream; NULL = none (silent)
    int (*submit)(void *ctx, void *stream, const float *frames, uint32_t nframes);  // 0 = ok
    uint32_t (*queued)(void *ctx, void *stream);               // frames not yet played, or SYSHOST_BACK_SINK_NO_QUEUE
    uint32_t (*period)(void *ctx, void *stream);               // device period in frames; 0 = unknown
    void (*close)(void *ctx, void *stream);
} SyshostBackSink;

// The null sink drops everything (benches: audio off). The hashing sink keeps a running FNV-1a 64 of the submitted
// bytes and a frame count, so a test or an audio soak can compare two runs without listening. Both have no device
// queue (queued() = SYSHOST_BACK_SINK_NO_QUEUE: real-time pacing; a fake clock makes that deterministic). The hashing
// sink's streams all feed the one hash (its stream handle is the sink itself).
typedef struct SyshostBackHashSink {
    SyshostBackSink sink;                                      // sink.ctx = this struct
    uint32_t rate, channels, opened, closed;
    uint64_t hash, frames, submits, nonzero_frames;
} SyshostBackHashSink;
void syshost__back_sink_null(SyshostBackSink *out);
void syshost__back_sink_hash_init(SyshostBackHashSink *s);
uint64_t syshost__back_fnv1a64(uint64_t h, const void *data, size_t n);
#define SYSHOST_BACK_FNV_SEED 0xcbf29ce484222325ull

// ---- files: read-only data (the game's packed data files, layered with mods) and writable save folders.
// Paths are '/'-separated and relative to the root they name.
#define SYSHOST_BACK_ROOT_DATA 0u   // read-only; a mods overlay may shadow entries
#define SYSHOST_BACK_ROOT_SAVE 1u   // writable
typedef struct SyshostBackFiles {
    void *ctx;
    // 0 = ok and *size set; -1 = not found
    int (*stat)(void *ctx, uint32_t root, const char *path, uint64_t *size, int *is_dir);
    // reads up to n bytes at off; returns bytes read or -1
    int64_t (*read)(void *ctx, uint32_t root, const char *path, uint64_t off, void *buf, uint64_t n);
    // replaces the whole file (save roots only); 0 = ok
    int (*write)(void *ctx, uint32_t root, const char *path, const void *buf, uint64_t n);
    int (*remove)(void *ctx, uint32_t root, const char *path);
    // calls fn for each entry of a folder, sorted by name; returns the entry count or -1
    int (*list)(void *ctx, uint32_t root, const char *dir, void (*fn)(void *user, const char *name, int is_dir), void *user);
} SyshostBackFiles;

// ---- fonts as the OS knows them (the lookup moved in from the graphics library's util/font.c in M1)
// The back end finds candidate files and reads bytes. It does not look inside a font: decoding, face cutting and the
// outline rules belong to the front end, which tries the candidates in the order given.
#define SYSHOST_BACK_FONT_SRC_ENV     1u
#define SYSHOST_BACK_FONT_SRC_DUMP    2u
#define SYSHOST_BACK_FONT_SRC_USER    3u
#define SYSHOST_BACK_FONT_SRC_SYSTEM  4u
#define SYSHOST_BACK_FONT_SRC_BUNDLED 5u
#define SYSHOST_BACK_FONT_SRC_BUTTONS 6u   // the embedded button-prompt bank (type 5)
typedef struct SyshostBackFontCandidate {
    uint32_t source;                                           // SYSHOST_BACK_FONT_SRC_USER or _SYSTEM from a query
    int32_t face_index;                                        // face of a collection file; -1 = unknown (see ps_name)
    char ps_name[64];                                          // with face_index -1: the face whose PostScript name this is ("" = none)
    char path[1024];                                           // UTF-8
} SyshostBackFontCandidate;
typedef struct SyshostBackFontSource {
    void *ctx;
    // The OS's candidates for a language tag ("" = the general sans font, "ja", "zh-cn", "zh-tw", "ko"), best first;
    // returns how many it wrote (<= max). extra_dir (may be NULL) is one more folder searched by file name, ranked as
    // a user folder (a font the player put next to the game). Candidates are by name, not checked.
    int (*query)(void *ctx, const char *lang, const char *extra_dir, SyshostBackFontCandidate *out, int max);
    // reads a whole file: *data malloc'd (caller frees; at least 16 bytes past *size are allocated); 0 = ok, -1 = missing
    int (*read_file)(void *ctx, const char *path, uint8_t **data, uint64_t *size);
    const uint8_t *bundled;                                    // the embedded fallback font (a plain TrueType file)
    uint64_t bundled_size;
    const uint8_t *buttons;                                    // the embedded button-prompt bank (assets/buttons, r13); NULL none
    uint64_t buttons_size;
} SyshostBackFontSource;

// The real OS source. Zero config = the OS defaults: Linux fontconfig (dlopen) then the usual font folders, macOS
// CoreText (dlopen) then the font folders, Windows the Fonts registry keys (TrueType entries only). A test points it at
// scratch folders and can force the dynamic OS query absent.
#define SYSHOST_BACK_FONT_OS_NO_SYSTEM_QUERY (1u << 0)         // no fontconfig / CoreText / registry, no system folders
typedef struct SyshostBackFontOsConfig {
    const char *const *user_dirs;                              // NULL-terminated; NULL = the OS's user font folders
    const char *const *system_dirs;                            // NULL-terminated; NULL = the OS's system font folders
    const char *dynamic_lib;                                   // library to dlopen for the OS query; NULL = the default name
    uint32_t flags;                                            // SYSHOST_BACK_FONT_OS_*
} SyshostBackFontOsConfig;
typedef struct SyshostBackFontOs {
    SyshostBackFontSource src;                                 // src.ctx = this struct
    SyshostBackFontOsConfig cfg;
} SyshostBackFontOs;
void syshost__back_font_os_init(SyshostBackFontOs *o, const SyshostBackFontOsConfig *cfg);   // cfg NULL = defaults
// the embedded M PLUS 1p Regular (SIL OFL 1.1, third_party/fonts/): a static TrueType file
const uint8_t *syshost__back_font_bundled(uint64_t *size);
// the embedded button-prompt bank (assets/buttons/syshost_buttons.ttf, made by tools/art/mkbuttonfont.py)
const uint8_t *syshost__back_font_buttons(uint64_t *size);

// ---- the set an instance runs on (the front end holds one; tests swap in fakes)
typedef struct SyshostBack {
    const SyshostBackClock *clock;
    SyshostBackSink *sink;
    const SyshostBackFiles *files;
    const SyshostBackFontSource *fonts;
} SyshostBack;
void syshost__back_default(SyshostBack *out);                  // posix clock, null sink, no files, the OS font source and the embedded font

#endif
