// audio-host output layer: streams of interleaved float frames (CONTRACTS.md section 3). SPDX-License-Identifier: MIT
//
// The seam between the renderer and a device. A stream is opened at a rate and a channel count, takes frames, and
// tells how many are still queued. The built-in outputs need nothing outside libc: null (drops everything; no queue:
// the caller paces in real time) and hash (a running FNV-1a 64 of the submitted bytes and counters: tests and soaks
// compare two runs without listening). legacy wraps a size-first table of the same functions given by an embedder.
#ifndef AUDIOHOST_OUT_H
#define AUDIOHOST_OUT_H
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  define AUDIOHOST_OUT_API
#else
#  define AUDIOHOST_OUT_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

#include "nxglue_abi.h"   // AudiohostOutConfig.abi: the library version, NXGLUE_ABI (S2L F2)

#define AUDIOHOST_OUT_NO_QUEUE 0xFFFFFFFFu   // queued(): no device queue: the caller paces in real time

// An output. The library calls a stream's functions only from that stream's own thread (its timer).
typedef struct AudiohostOut {
    void *ctx;
    void *(*open)(void *ctx, const char *who, uint32_t rate, uint32_t channels);   // a stream; NULL = none (silent)
    int (*submit)(void *ctx, void *stream, const float *frames, uint32_t nframes);  // 0 = ok
    uint32_t (*queued)(void *ctx, void *stream);               // frames not yet played, or AUDIOHOST_OUT_NO_QUEUE
    uint32_t (*period)(void *ctx, void *stream);               // device period in frames; 0 = unknown
    void (*close)(void *ctx, void *stream);
} AudiohostOut;

// The hashing output: every stream feeds the one hash (its stream handle is the output itself).
typedef struct AudiohostOutHash {
    AudiohostOut out;                                          // out.ctx = this struct
    uint32_t rate, channels, opened, closed;
    uint64_t hash, frames, submits, nonzero_frames;
} AudiohostOutHash;

// An embedder's own device table (size first; the same functions as AudiohostOut, each optional).
typedef struct AudiohostOutTable {
    uint32_t size;                                             // sizeof(AudiohostOutTable)
    void *ctx;
    void *(*open)(void *ctx, const char *who, uint32_t rate, uint32_t channels);
    int (*submit)(void *ctx, void *stream, const float *frames, uint32_t nframes);
    uint32_t (*queued)(void *ctx, void *stream);
    uint32_t (*period)(void *ctx, void *stream);
    void (*close)(void *ctx, void *stream);
} AudiohostOutTable;
// The legacy output: AudiohostOut calls forwarded to a copy of the table (a missing function: no stream, accepted,
// no queue, unknown period, nothing). 0 = ok; -1 = the table is shorter than its version-1 size.
typedef struct AudiohostOutLegacy {
    AudiohostOut out;                                          // out.ctx = this struct
    AudiohostOutTable table;
} AudiohostOutLegacy;

// Clock and periodic timers (the renderer's frame tick and the audio out's 1 ms tick are timers, so a fake clock runs
// them deterministically). NULL in the config = the library's own POSIX clock (one thread per timer).
typedef struct AudiohostClock {
    void *ctx;
    uint64_t (*monotonic_ns)(void *ctx);
    int64_t (*wall_s)(void *ctx);                               // (unused by audio-host; the table shape is shared)
    void (*sleep_until)(void *ctx, uint64_t deadline_ns);       // (unused by audio-host)
    // fn runs on a thread named `name` or inside the fake clock's advance. Returns a timer id, 0 = failure.
    uint32_t (*timer_start)(void *ctx, const char *name, uint64_t period_ns, void (*fn)(void *user), void *user);
    void (*timer_stop)(void *ctx, uint32_t id);                 // waits until fn is not running; fn never runs after it
} AudiohostClock;

// ==== The library output (ABI 2, AH3; CONTRACTS section 3.2). audio-host owns the device: the device rule (an empty /
// "display" choice, the default (owner 12-10), plays on the audio device of the display that shows the game window
// (audiohost_out_set_display; Linux: connector -> ELD / jack / card -> sink), the OS default while that display is not
// known or has no audio; "system" / "default" follows the OS default; a saved device that is present is used by name;
// a saved device that is absent falls back to the default rule until it returns; no device = real-time pacing,
// retried), the menu's
// Volume and Audio output, the profile table (src/back/profiles.tsv: back end, driver, period, queue target by device
// facts) and the latency calibration (audio_latency = auto: a silent trial of a few periods per output device at
// create, cached by device; one period step up on runtime underruns, saved). A back end (AudiohostOutBackend) gives
// the devices; libaudiohost_sdl.a has the SDL3 one (audiohost_out_backend_sdl, include/audiohost_out_sdl.h).
#define AUDIOHOST_OUT_NAME 160                                 // a device name, NUL included

// One calibration trial: a silent stream at a requested period for a few hundred ms, measured on the device's thread.
typedef struct AudiohostOutTrial {
    uint32_t size;                                             // sizeof(AudiohostOutTrial)
    uint32_t period;                                           // the period the device actually ran (frames at rate)
    uint32_t callbacks;                                        // device callbacks seen (after the first two: prefill)
    uint32_t late;                                             // callbacks later than 2 periods after the one before
    uint32_t p99_gap_us, max_gap_us;                           // callback gaps
} AudiohostOutTrial;

// A device back end (size first; every function may be NULL unless marked). One stream's calls come from one thread.
typedef struct AudiohostOutBackend {
    uint32_t size;                                             // sizeof(AudiohostOutBackend)
    const char *name;                                          // "sdl3", "fake", ...
    void *ctx;
    // Start (required): drivers is the profile's driver list ("pipewire,pulseaudio"; "" = the back end's own order).
    // Answers the driver that came up, NULL = none (the output is then silent with real-time pacing).
    const char *(*start)(void *ctx, const char *drivers);
    void (*stop)(void *ctx);
    // The playback devices now, in the order they appeared (-1 = unknown); a repeated name gets " #2", " #3", ... (the
    // display rule maps the sound server's sinks to these names by that order).
    int (*devices)(void *ctx, char (*names)[AUDIOHOST_OUT_NAME], int cap);
    int (*default_device)(void *ctx, char *name, size_t n);                  // the OS default's name; 0 = ok
    // device "" = the OS default (the back end follows it when the OS changes it). period 0 = the device's own.
    void *(*open)(void *ctx, const char *device, uint32_t rate, uint32_t channels, uint32_t period);   // required
    int (*submit)(void *ctx, void *stream, const float *frames, uint32_t nframes);                     // required
    uint32_t (*queued)(void *ctx, void *stream);                                                        // required
    uint32_t (*period)(void *ctx, void *stream);
    void (*set_gain)(void *ctx, void *stream, float gain);
    int (*device_of)(void *ctx, void *stream, char *name, size_t n);       // the device a stream plays on; 0 = ok
    void (*close)(void *ctx, void *stream);                                // required
    int (*trial)(void *ctx, const char *device, uint32_t rate, uint32_t channels, uint32_t period, uint32_t ms,
                 AudiohostOutTrial *t);                                    // 0 = measured
} AudiohostOutBackend;

// The device facts the profile table matches (read from the live system at create, or given: tests).
typedef struct AudiohostOutFacts {
    uint32_t size;                                             // sizeof(AudiohostOutFacts)
    char os[16];                                               // linux, windows, macos, android
    char id[32];                                               // /etc/os-release ID
    char soc[64];                                              // the device tree's last compatible string ("" = none)
    char server[32];                                           // the driver that came up: pipewire, pulseaudio, wasapi, ...
    char transport[16];                                        // of the device in use: hdmi, usb, bluetooth, network, dummy, analog, unknown
} AudiohostOutFacts;

// The knobs the table (and the overrides) chose.
typedef struct AudiohostOutRules {
    uint32_t size;                                             // sizeof(AudiohostOutRules)
    char api[64];                                              // "sdl" or "sdl:<driver list>", or "null"
    uint32_t period;                                           // requested device period, frames; 0 = the device's own
    uint32_t target;                                           // queue target, frames; 0 = the front's rule (2 periods + 1 block)
    uint32_t grow;                                             // 1 = one period step up after runtime underruns (saved)
    uint32_t extra_ms;                                         // added to the queue target (bluetooth, network sinks)
    char row[96];                                              // the matched row's note (for the log)
} AudiohostOutRules;

typedef struct AudiohostOutConfig {
    uint32_t size, abi;                                        // sizeof(AudiohostOutConfig), NXGLUE_ABI
    const AudiohostOutBackend *backend;                        // NULL = no device (silent; real-time pacing). Copied
    void *ctx;                                                 // for log and setting
    void (*log)(void *ctx, int level, const char *msg);        // AUDIOHOST_LOG_* levels (audiohost.h); NULL = none
    // A setting by its AUDIOHOST_<X> name (src/settings/settings.tsv); NULL = unset. NULL hook = the environment:
    // AUDIOHOST_<X>, then <settings_prefix>_<X>.
    const char *(*setting)(void *ctx, const char *name);
    const char *settings_prefix;
    const char *device;                                        // the saved Audio output choice; NULL / "" / "display" = the display's device, "system" / "default" = the OS default
    uint32_t volume;                                           // the Volume row, percent (0..200); 0 here = 100
    const char *cache_dir;                                     // the calibration cache's folder (the port's data root); NULL = no cache
    const AudiohostOutFacts *facts;                            // NULL = read the live system
    uint64_t (*monotonic_ns)(void *ctx);                       // NULL = CLOCK_MONOTONIC (tests give a fake)
} AudiohostOutConfig;

typedef struct AudiohostOutput AudiohostOutput;

// What the Audio output row shows (and the log says).
typedef struct AudiohostOutCurrent {
    uint32_t size;                                             // sizeof(AudiohostOutCurrent)
    char setting[AUDIOHOST_OUT_NAME];                          // "" = the display rule, "system" = the system default
    char device[AUDIOHOST_OUT_NAME];                           // where the streams play now ("" = none)
    char os_default[AUDIOHOST_OUT_NAME];
    int connected;                                             // the saved device is present (1 for the system default)
    uint32_t period;                                           // the device period in use (calibrated, table or override)
    char latency[8];                                           // auto, low, safe
    char driver[32];                                           // the back end's driver ("" = none)
} AudiohostOutCurrent;

// 0 = ok; -1 = bad config (NULL, size, abi). With no device or a failing back end the output still works, silent.
AUDIOHOST_OUT_API int audiohost_out_create(const AudiohostOutConfig *cfg, AudiohostOutput **out);
AUDIOHOST_OUT_API void audiohost_out_destroy(AudiohostOutput *o);    // after every stream is closed
AUDIOHOST_OUT_API AudiohostOut *audiohost_out_get(AudiohostOutput *o); // for AudiohostConfig.out (lives with o)
// The playback devices of the moment (no repeats); names stay valid until the next call. Any thread.
AUDIOHOST_OUT_API uint32_t audiohost_out_devices(AudiohostOutput *o, const char **names, uint32_t cap);
AUDIOHOST_OUT_API void audiohost_out_select(AudiohostOutput *o, const char *name);   // the row's choice; streams move at their next tick
// The display that shows the game window (SDL's display name: a connector name such as "HDMI-A-2", or text holding
// one, or the monitor's name; "" = not known). The embedder calls it when the window opens or moves; any thread.
AUDIOHOST_OUT_API void audiohost_out_set_display(AudiohostOutput *o, const char *display);
AUDIOHOST_OUT_API void audiohost_out_current(AudiohostOutput *o, AudiohostOutCurrent *cur);
AUDIOHOST_OUT_API void audiohost_out_set_gain(AudiohostOutput *o, uint32_t percent);   // the Volume row, live
AUDIOHOST_OUT_API void audiohost_out_rules(AudiohostOutput *o, AudiohostOutRules *p, AudiohostOutFacts *f);
// The table alone (tests, tools): the row for these facts, before overrides.
AUDIOHOST_OUT_API void audiohost_out_rules_match(const AudiohostOutFacts *f, AudiohostOutRules *p);
AUDIOHOST_OUT_API void audiohost_out_facts_read(AudiohostOutFacts *f);   // the live system (server and transport left "")

#define AUDIOHOST_OUT_FNV_SEED 0xcbf29ce484222325ull

AUDIOHOST_OUT_API void audiohost_out_null(AudiohostOut *out);
AUDIOHOST_OUT_API void audiohost_out_hash_init(AudiohostOutHash *h);
AUDIOHOST_OUT_API int audiohost_out_legacy_init(AudiohostOutLegacy *l, const AudiohostOutTable *t);
AUDIOHOST_OUT_API uint64_t audiohost_out_fnv1a64(uint64_t h, const void *data, size_t n);
AUDIOHOST_OUT_API const AudiohostClock *audiohost_out_clock_posix(void);   // the default clock

#ifdef __cplusplus
}
#endif
#endif
