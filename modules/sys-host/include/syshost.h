// sys-host: Horizon OS system services for static recompilations of Switch games (CONTRACTS.md).
// SPDX-License-Identifier: MIT
//
// M0 (2026-11-13): the skeleton. Every call below exists and checks its arguments; the service calls answer
// SYSHOST_E_UNIMPLEMENTED until their milestone (pl: M1, audren / audout: M2 (in), see CONTRACTS.md section 4).
// Guest addresses are uint64_t everywhere; no public struct has a pointer-width-dependent guest field.
#ifndef SYSHOST_H
#define SYSHOST_H
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  define SYSHOST_API
#else
#  define SYSHOST_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

// ---- versions (CONTRACTS section 1). The library version is NXGLUE_ABI (nxglue_abi.h, lib-rename S2L F2): SyshostConfig.abi
// and SyshostHost.abi carry it; fields added later are read by size. Not frozen before v0.3.0: ports pin a commit.
#include "nxglue_abi.h"
#define SYSHOST_VERSION_MAJOR 0
#define SYSHOST_VERSION_MINOR 2
#define SYSHOST_VERSION_PATCH 3

// ---- results (0 = success; plain ints)
#define SYSHOST_OK                0
#define SYSHOST_E_INVALID        -1   // NULL argument, size below the version-1 size, bad value
#define SYSHOST_E_ABI            -2   // SyshostConfig.abi or SyshostHost.abi is not NXGLUE_ABI
#define SYSHOST_E_NO_MEMORY      -3
#define SYSHOST_E_UNIMPLEMENTED  -4   // the call's milestone has not landed (M0); never returned for a known call after v0.3.0
#define SYSHOST_E_NOT_FOUND      -5   // unknown object id; unknown menu key
#define SYSHOST_E_LOCKED         -6   // r4: a menu value the environment set (a lower origin cannot change it)
#define SYSHOST_E_LIMIT          -7   // r4: an output array is too small (*count says how many are needed)
#define SYSHOST_E_IO             -8   // 13: a file could not be written (syshost_game_identity_export)

// SYSHOST_HAS(s, T, field): the struct *s (of type T, size in s->size) is large enough to hold field.
#define SYSHOST_HAS(s, T, field) \
    ((s)->size >= offsetof(T, field) + sizeof(((T *)0)->field))

#define SYSHOST_GUEST_LP64  0u   // AArch64 guest
#define SYSHOST_GUEST_ILP32 1u   // AArch32 guest (an A32 game): pointers and size_t in SDK structs are 4 bytes

#define SYSHOST_LOG_ERROR 0
#define SYSHOST_LOG_WARN  1
#define SYSHOST_LOG_INFO  2
#define SYSHOST_LOG_DEBUG 3

typedef struct SyshostInstance SyshostInstance;
struct SyshostPad;   // M6 (hid): defined with the hid module

// The host table: the port supplies it; sys-host calls it. Pointers may be NULL where marked optional.
typedef struct SyshostHost {
    uint32_t size, abi;                                         // sizeof(SyshostHost), NXGLUE_ABI
    void *ctx;
    void (*log)(void *ctx, int level, const char *msg);         // optional
    void (*fatal)(void *ctx, const char *msg);                  // required; never returns
    // guest memory
    void *(*guest_alloc)(void *ctx, uint64_t size, uint64_t align, uint64_t *guest_addr);
    void (*guest_free)(void *ctx, uint64_t guest_addr);
    void *(*g2h)(void *ctx, uint64_t guest_addr, uint64_t size, int write);   // NULL = not mapped
    void (*os_write)(void *ctx, uint64_t guest_addr, uint64_t size);         // optional: before the OS writes guest pages
    // kernel objects (port-owned in M1-M6)
    uint32_t (*event_create)(void *ctx, uint32_t *readable_handle);          // returns an event id (0 = failure)
    void (*event_signal)(void *ctx, uint32_t event_id);
    void (*event_clear)(void *ctx, uint32_t event_id);
    uint32_t (*shmem_create)(void *ctx, uint64_t size, void (*on_map)(void *user, void *host, uint64_t size), void *user);
    int (*tmem_resolve)(void *ctx, uint32_t handle, uint64_t *guest_addr, uint64_t *size);
    void (*block_begin)(void *ctx);                             // the calling guest thread is about to sleep
    void (*block_end)(void *ctx);
    void (*thread_name)(void *ctx, const char *name);           // optional: names the library's own threads
    // UI and input, optional (NULL = the feature answers "not available")
    int (*ui_keyboard)(void *ctx, const char *initial, int max_len, char *out, int cap);
    void (*ui_notice)(void *ctx, const char *title, const char *text);
    int (*pad_poll)(void *ctx, int player, struct SyshostPad *out);           // M6
} SyshostHost;

// The audio output (M2, CONTRACTS 4.2): the port's device side of audren and audout. Interleaved float frames at the
// stream's rate. The library calls a stream's functions only from that stream's own thread (the audren / audout timer,
// or the guest thread in lockstep mode), so a port may reopen a device inside submit / queued (an output device change).
#define SYSHOST_SINK_NO_QUEUE 0xFFFFFFFFu   // queued(): this stream has no device queue now: the library paces in real time
typedef struct SyshostAudioSink {
    uint32_t size;                                              // sizeof(SyshostAudioSink)
    void *ctx;
    // who: "audren" or "audout" (log tag). NULL = no stream at all (audio off): the library paces in real time, silent.
    void *(*open)(void *ctx, const char *who, uint32_t rate, uint32_t channels);
    int (*submit)(void *ctx, void *stream, const float *frames, uint32_t nframes);   // 0 = ok
    uint32_t (*queued)(void *ctx, void *stream);                // frames not played yet, or SYSHOST_SINK_NO_QUEUE
    uint32_t (*period)(void *ctx, void *stream);                // the device period in frames at the stream's rate; 0 = unknown
    void (*close)(void *ctx, void *stream);
} SyshostAudioSink;

typedef struct SyshostConfig {
    uint32_t size, abi;                  // sizeof(SyshostConfig), NXGLUE_ABI
    const SyshostHost *host;             // required; copied at create
    uint32_t guest_abi;                  // SYSHOST_GUEST_*
    uint32_t flags;                      // none yet; unknown bits are SYSHOST_E_INVALID
    const char *settings_prefix;         // the port's env prefix ("MYPORT"); NULL = the profile's [port] prefix, else SYSHOST_ names only
    // ---- M2 (size-gated: a version-1 config without them gets the defaults)
    // (lib-rename F5: the M2 audio sink and work-buffer fields are gone; their slots stay so the layout does not move)
    const void *reserved_m2_sink;        // ignored (was audio_sink)
    uint64_t reserved_m2_work;           // ignored (was audren_work_buffer; audio-host owns the work-buffer size)
    // ---- ABI 6 (size-gated). The audio services (audren:u, audout:u, hwopus) are audio-host's (modules/audio-host);
    // sys-host forwards them to this instance, which the embedder made and still owns (core/rt's bridge: it outlives
    // the sys-host instance). NULL = sys-host makes one itself on .audio_out (audio-host reads its own AUDIOHOST_ / <prefix>_ settings).
    struct AudiohostInstance *audio;
    // ---- ABI 6 (size-gated, second field of the step). audio-host's library output (audiohost_out_get of an AudiohostOutput: the device rule,
    // Volume, the profile table, the latency calibration) for the instance sys-host makes when .audio is NULL; it wins
    // The port keeps the AudiohostOutput (it outlives the sys-host instance). NULL = the null output (silent).
    struct AudiohostOut *audio_out;
} SyshostConfig;

// ---- IPC level (CONTRACTS section 3): mirrors the ports' IpcReq / IpcResp
typedef struct SyshostBuf { uint64_t addr, size; } SyshostBuf;
typedef struct SyshostReq {
    uint32_t size, type, cmd;
    const uint8_t *data;
    uint32_t data_size;
    uint64_t pid;
    uint32_t copy_handles[8], move_handles[8];
    int ncopy, nmove;
    SyshostBuf x[8], a[8], b[8], c[8];
    int nx, na, nb, nc;
} SyshostReq;
typedef struct SyshostResp {
    uint32_t size, result;
    uint8_t data[0x200];
    uint32_t data_size;
    uint32_t copy_handles[8], move_handles[8];
    int ncopy, nmove;
    uint32_t objects[8];                 // sys-host object ids of new objects
    int nobjects;
} SyshostResp;

SYSHOST_API const char *syshost_version_string(void);           // "sys-host 0.2.3 abi <NXGLUE_ABI> (<rev>)"
SYSHOST_API const char *syshost_result_name(int result);        // "SYSHOST_E_INVALID", ...; "?" if unknown
// (14) the port profile file this run reads (shared/profile/README.md; an app of many port units gives the selected
// unit's). Call it before any other call: the library reads the file at its first lookup, which can come before
// syshost_create (syshost_menu_rows_all). NXGLUE_PROFILE (the player's or launcher's) still wins. path NULL = the
// default (nxglue.profile beside the executable), "none" = no profile. SYSHOST_OK; SYSHOST_E_LOCKED the file was
// already read (nothing changes; logged); SYSHOST_E_INVALID the path is too long. The movie archive has its own call
// (syshost_movie_profile_use).
SYSHOST_API int syshost_profile_use(const char *path);

SYSHOST_API int syshost_create(const SyshostConfig *cfg, SyshostInstance **out);
SYSHOST_API void syshost_destroy(SyshostInstance *inst);        // NULL is ignored
SYSHOST_API int syshost_reset(SyshostInstance *inst);           // in-place reboot (CONTRACTS 2.3)

SYSHOST_API uint32_t syshost_service_open(SyshostInstance *inst, const char *name);   // 0 = unknown service
SYSHOST_API int syshost_object_request(SyshostInstance *inst, uint32_t object, const SyshostReq *req, SyshostResp *resp);
SYSHOST_API void syshost_object_release(SyshostInstance *inst, uint32_t object);

// ---- menu rows (CONTRACTS 6.1, r4): the standard Audio and System rows, the same keys, wording and order in every
// port. sys-host owns the table (key, type, default, range, help, section) and one instance's values; the port puts
// the rows on its "audio" and "system" pages through its graphics library's row API, or converts them with
// include/syshost_setdesc.h. The port applies the values whose effect it owns (volume: its sink gain; audio_device:
// its sink's device; movie_audio: its movie player); sys-host applies reverb (the audren switch) and answers language
// and region (syshost_system: what the game's set / am calls must return).
enum { SYSHOST_MENU_AUDIO = 0, SYSHOST_MENU_SYSTEM = 1, SYSHOST_MENU_SECTIONS = 2, SYSHOST_MENU_ALL = -1 };
#define SYSHOST_MENU_MAX_ROWS 16
#define SYSHOST_MENU_TEXT_SIZE 160      // the longest text form (an audio device name), NUL included
#define SYSHOST_USER_NAME_MAX 31        // user_name bytes (acc ProfileBase nickname[0x20]: 31 + NUL); the menu keyboard
                                        // takes 10 characters, as the console's own nickname entry
// row types (the numbers of the shared settings_desc.h)
#define SYSHOST_SET_BOOL   1u
#define SYSHOST_SET_INT    2u
#define SYSHOST_SET_CHOICE 3u
#define SYSHOST_SET_DEVICE 4u           // a name from a run-time list (the port's audio devices); "" = the OS default
#define SYSHOST_SET_TEXT   5u           // free text the player types (user_name; settings_desc STRING + F_TEXT_EDIT: the
                                        // on-screen keyboard). A consumer that does not know it shows the text read-only
// audiences and origins (the numbers of the shared settings_desc.h)
#define SYSHOST_AUD_PLAYER   1u
#define SYSHOST_AUD_ADVANCED 2u
#define SYSHOST_AUD_DEBUG    3u
#define SYSHOST_ORIGIN_DEFAULT 0u
#define SYSHOST_ORIGIN_PORT    1u
#define SYSHOST_ORIGIN_INI     2u
#define SYSHOST_ORIGIN_MENU    3u
#define SYSHOST_ORIGIN_ENV     4u
typedef struct SyshostMenuRow {
    uint32_t size;               // in: the caller's sizeof(SyshostMenuRow); out: what was written
    uint32_t section;            // SYSHOST_MENU_*
    uint32_t order;              // section * 100 + position: the sort key, equal in every port
    int32_t setting;             // the row's index in the library table
    const char *name;            // the ini key ("volume")
    const char *label;           // at most 26 printable ASCII characters
    const char *help;            // one line
    const char *unit;            // "%"; NULL none
    uint32_t type;               // SYSHOST_SET_*
    uint32_t audience, live;     // SYSHOST_AUD_*; live 1: applies at once, 0: at the next start
    int32_t min, max, step, def, scale;   // INT the value, BOOL 0 / 1, CHOICE the choice index; scale 1 (whole numbers)
    uint32_t choice_count;       // CHOICE: syshost_menu_choice
    const char *page;            // the standard page id: "audio" or "system"
    const char *env;             // the environment suffix X: SYSHOST_<X> (or <prefix>_<X>) sets and locks it
    const char *def_text;        // the default's text form ("100", "1", "auto"; "" = the OS default device)
} SyshostMenuRow;
// The rows of one section (or SYSHOST_MENU_ALL), in order. E_LIMIT: cap too small (*count = the number needed,
// nothing written past cap). r4 lists every row on every port (no gating).
SYSHOST_API int syshost_menu_rows(SyshostInstance *inst, int section, SyshostMenuRow *out, int cap, int *count);
// The same rows without an instance: for a static settings list made before syshost_create.
SYSHOST_API int syshost_menu_rows_all(int section, SyshostMenuRow *out, int cap, int *count);
// Choice k (0 .. choice_count - 1) of a CHOICE row: its value (= k), label (at most 16 characters) and ini text.
SYSHOST_API int syshost_menu_choice(const SyshostMenuRow *row, int k, int32_t *value, const char **label, const char **text);
// One value of the instance: the integer form (*v; DEVICE: 0), the text form (text / n), the origin. Each output may be
// NULL. E_NOT_FOUND: no such key. Any thread. The text form is the ini form: a "%" row gives the v0.2.1 fraction
// (volume 80 -> "0.80"), so older binaries read a newer ini at the same level; *v and the menu are percent.
SYSHOST_API int syshost_menu_get(SyshostInstance *inst, const char *name, int32_t *v, char *text, uint32_t n, uint32_t *origin);
// Store a value from a text form with its origin (SYSHOST_ORIGIN_*). E_NOT_FOUND: no such key; E_INVALID: not one of
// the row's forms or out of range (nothing changed); E_LOCKED: the environment set it and origin is below ENV. Forms:
// BOOL 0 1 on off true false; INT a whole number ("100", "100%") or, on a "%" row, a decimal fraction ("1.00" = 100,
// the v0.2.1 ini form); CHOICE the choice text or label, any case; DEVICE any name shorter than SYSHOST_MENU_TEXT_SIZE;
// TEXT (user_name) any UTF-8 text: control characters and invalid bytes dropped, cut at a whole character to
// SYSHOST_USER_NAME_MAX bytes; "" = the default (Player).
// A reverb change switches the audren reverb at once (audiohost_set AUDIOHOST_SET_REVERB). Any thread.
SYSHOST_API int syshost_menu_set(SyshostInstance *inst, const char *name, const char *text, uint32_t origin);

// ---- the language and region the game sees (CONTRACTS 6.2, r4). set:GetLanguageCode and am GetDesiredLanguage answer
// `language` (packed: language_code); set:GetRegionCode answers `region` (SetRegion 0 JPN 1 USA 2 EUR 3 AUS 4 CHN
// 5 KOR 6 TWN).
// Auto language: the host locale (Linux: LC_ALL, LC_MESSAGES, LANG; other hosts: en-US), en-US when it is none of the
// menu's languages; when the game's locales are known and the OS language is not one of them: en-US if the game has
// it, else the game's first language in the Language row's order.
// Auto region: the regions the game was released in, from the user's own dump at run time (its locales:
// regions, else the regions of its languages; unknown = all). One region: that one. Several: the tie-break is the OS
// locale's country (en_GB -> eur), then the region the effective language implies (ja -> jpn, en-US -> usa, ...); with
// a Language setting the language's region comes first. Neither among the game's: the first of usa eur jpn aus kor chn
// twn that the game has. syshost_system logs each new outcome ("[syshost] system: ...").
typedef struct SyshostGameLocales {
    uint32_t size;               // the caller's sizeof(SyshostGameLocales)
    uint32_t languages;          // bit k: Language row choice k (1 ja .. 11 zh-TW) is in the game; 0 = unknown
    uint32_t regions;            // bit k: Region row choice k (1 jpn .. 7 twn) is a release region; 0 = unknown
    const char *source;          // for the log ("control data", "game file names"); must outlive the instance
} SyshostGameLocales;
// From the game's control data (NACP bytes, at least 0x3030): its supported languages and the regions they imply.
// E_NOT_FOUND: no menu language among them.
SYSHOST_API int syshost_game_locales_nacp(const void *nacp, size_t size, SyshostGameLocales *out);
// From locale names the game's files are sorted by: "USen" "EUfr" "JPja" "KRko" "CNzh" "TWzh" (region + language) or
// "en-US" / "fr_CA" / "ja" (language [+ country]); other names are skipped. E_NOT_FOUND: none matched.
SYSHOST_API int syshost_game_locales_names(const char *const *names, uint32_t n, SyshostGameLocales *out);
// Give the instance the game's locales (NULL: forget them); logs the resolved language and region.
SYSHOST_API int syshost_system_game(SyshostInstance *inst, const SyshostGameLocales *game);
typedef struct SyshostSystem {
    uint32_t size;               // in: the caller's sizeof(SyshostSystem)
    char language[8];            // "en-US", "ja", "zh-CN", ...: the code the game is told
    uint64_t language_code;      // the same bytes packed little-endian, as set:GetLanguageCode returns them
    int32_t set_language;        // its index in the console's language list (MakeLanguageCode)
    int32_t region;              // SetRegion 0..6
    const char *source;          // the language's: "setting", "LC_ALL", "LC_MESSAGES", "LANG", "default" or "game"
    const char *region_name;     // "jpn", "usa", "eur", "aus", "chn", "kor", "twn"
    const char *region_source;   // "setting", "game", "OS locale country" or "language"
} SyshostSystem;
// language / region: the Language / Region rows' choice values (0 = auto). locale: the host locale for auto (NULL:
// read the environment as above). game: the game's locales (NULL: unknown). syshost_system uses the instance's values
// and the locales syshost_system_game gave it.
SYSHOST_API int syshost_system_resolve(int32_t language, int32_t region, const char *locale, const SyshostGameLocales *game, SyshostSystem *out);
SYSHOST_API int syshost_system(SyshostInstance *inst, SyshostSystem *out);
// ---- the game's identity (SYSHOST_ABI 13, CONTRACTS 6.3): its official title, publisher, version and icon, read at
// run time from the control data in the player's own dump (control.nacp + icon_<Language>.dat). Nothing derived from
// it is shipped or committed; logs keep the port's code and the title id, never the title.
typedef struct SyshostGameIdentity {
    uint32_t size;                // the caller's sizeof(SyshostGameIdentity)
    uint32_t language;            // Language row choice the strings are in (1 ja .. 11 zh-TW); 0 = an entry with no row choice
    char title[0x201];            // UTF-8, from the control data's entry for that language (control characters -> ' ')
    char publisher[0x101];
    char display_version[0x11];
    char icon_path[1024];         // the matching icon_<Language>.dat in control_dir; "" = none
    const char *source;           // for the log ("control data"); must outlive the instance
} SyshostGameIdentity;
// From control_dir (control.nacp, icon_<Language>.dat). language: a Language row choice (1..11); 0 = the instance's
// language (syshost_system), else American English, else the first entry with a title. With inst, the control data's
// locales are given to it first (syshost_system_game), so the Language / Region rows use the same read. inst may be
// NULL (language 0 then means American English first). E_NOT_FOUND: no control.nacp or no entry with a title (the
// port's own name and art stay); E_INVALID: NULL, size below sizeof(SyshostGameIdentity), language above 11.
SYSHOST_API int syshost_game_identity_dir(SyshostInstance *inst, const char *control_dir, uint32_t language, SyshostGameIdentity *out);
// Give the instance the identity (NULL: forget it). The icon (JPEG) is decoded and kept in the instance; an icon that
// does not decode is logged and dropped (the title stays). Logs "[syshost] game identity: language N, icon WxH".
SYSHOST_API int syshost_system_game_identity(SyshostInstance *inst, const SyshostGameIdentity *id);
// Write <out_dir>/<stem>.png (the icon, re-encoded; only when one decoded) and <stem>.title (the title, one UTF-8 line)
// for the OS menu, each through a temporary file + rename. Player's machine only. stem: [A-Za-z0-9._-], 1-64 bytes,
// not starting with '.'. E_NOT_FOUND: no identity given; E_INVALID: bad stem or out_dir; E_IO: a write failed.
SYSHOST_API int syshost_game_identity_export(SyshostInstance *inst, const char *out_dir, const char *stem);
// The Audio output rule: the index of the saved device when it is present (exact name first, then any
// case), else -1 = the OS default output. saved NULL or "": -1 (follow the OS default, also when it changes).
SYSHOST_API int syshost_audio_device_pick(const char *saved, const char *const *present, uint32_t n);

// ---- symbol level
// pl (shared font), M1. type: the SDK's SharedFontType (0 Standard ... 5 NintendoExt). On success *guest_addr / *size
// name the font in guest memory (allocated once through guest_alloc). Never calls SyshostHost.fatal (CONTRACTS 4.1).
SYSHOST_API int syshost_pl_font(SyshostInstance *inst, uint32_t type, uint64_t *guest_addr, uint64_t *size);

// ---- button prompts (r13, SYSHOST_ABI 7; CONTRACTS 4.11, docs/BUTTON-PROMPTS.md). The button type (5) is sys-host's own
// glyph bank font unless the player gave NXGLUE_FONT=ext:<file> or chose "Console font" (row button_prompts) with a dump.
// The bank draws every host button of four pad families plus keycaps; which drawing a console button code shows
// follows: glyph(code) = drawing[set][host control bound to the console control the code names][style]. The set is
// the row value (auto, nintendo, xbox, playstation, keyboard, positional, console); Auto picks it from the facts below.
// sys-host never reads an input library: the program hands it the facts (the nxglue input binder does).
enum { SYSHOST_BTN_DEV_NONE = 0, SYSHOST_BTN_DEV_PAD = 1, SYSHOST_BTN_DEV_KEYBOARD = 2 };   // the active device class
enum { SYSHOST_BTN_FAM_GENERIC = 0, SYSHOST_BTN_FAM_XBOX, SYSHOST_BTN_FAM_PLAYSTATION, SYSHOST_BTN_FAM_NINTENDO,
       SYSHOST_BTN_FAM_BUILTIN, SYSHOST_BTN_FAM_STEAM };                                   // the pad's family
// the console controls a button code names (index of SyshostButtonFacts.pad / .key)
enum { SYSHOST_BTN_A = 0, SYSHOST_BTN_B, SYSHOST_BTN_X, SYSHOST_BTN_Y, SYSHOST_BTN_L, SYSHOST_BTN_R, SYSHOST_BTN_ZL,
       SYSHOST_BTN_ZR, SYSHOST_BTN_SL, SYSHOST_BTN_SR, SYSHOST_BTN_UP, SYSHOST_BTN_DOWN, SYSHOST_BTN_LEFT,
       SYSHOST_BTN_RIGHT, SYSHOST_BTN_PLUS, SYSHOST_BTN_MINUS, SYSHOST_BTN_HOME, SYSHOST_BTN_LSTICK, SYSHOST_BTN_RSTICK,
       SYSHOST_BTN_CONTROLS = 24 };
// host pad controls by position (the bank's order)
enum { SYSHOST_BTN_POS_NONE = -1, SYSHOST_BTN_POS_SOUTH = 0, SYSHOST_BTN_POS_EAST, SYSHOST_BTN_POS_WEST,
       SYSHOST_BTN_POS_NORTH, SYSHOST_BTN_POS_L1, SYSHOST_BTN_POS_R1, SYSHOST_BTN_POS_L2, SYSHOST_BTN_POS_R2,
       SYSHOST_BTN_POS_BACK, SYSHOST_BTN_POS_START, SYSHOST_BTN_POS_GUIDE, SYSHOST_BTN_POS_L3, SYSHOST_BTN_POS_R3,
       SYSHOST_BTN_POS_UP, SYSHOST_BTN_POS_DOWN, SYSHOST_BTN_POS_LEFT, SYSHOST_BTN_POS_RIGHT, SYSHOST_BTN_POS_SL,
       SYSHOST_BTN_POS_SR, SYSHOST_BTN_POS_LS, SYSHOST_BTN_POS_RS, SYSHOST_BTN_POS_COUNT };
typedef struct SyshostButtonFacts {
    uint32_t size;                        // the caller's sizeof(SyshostButtonFacts)
    uint32_t device;                      // SYSHOST_BTN_DEV_*: the device player 1 last used
    uint32_t family;                      // SYSHOST_BTN_FAM_*: that pad's family (device PAD)
    uint32_t letters;                     // a device fact: the family whose letters a built-in pad prints (XBOX,
                                          // PLAYSTATION, NINTENDO); GENERIC = none known (Auto then shows positions)
    int16_t pad[SYSHOST_BTN_CONTROLS];    // per console control: SYSHOST_BTN_POS_* bound on pads, -1 none
    int16_t key[SYSHOST_BTN_CONTROLS];    // per console control: the bound key (USB usage, page 7), 0 none
} SyshostButtonFacts;
// Give the instance the facts (NULL: forget them; then the set is Nintendo letters at the console's own positions,
// the picture before r13). Any thread. Read at the game's first type-5 request; a later call (or a button_prompts
// change) rewrites the cmap of the guest copy in place, which an engine that cached its glyphs shows only after a
// restart. E_INVALID: size below the version-1 size.
SYSHOST_API int syshost_pl_buttons(SyshostInstance *inst, const SyshostButtonFacts *facts);

#ifdef __cplusplus
}
#endif
#endif
