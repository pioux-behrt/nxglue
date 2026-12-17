// audio-host: the Switch audio front end (audren:u, audout:u, hwopus) over the audio core and the output layer
// (CONTRACTS.md). SPDX-License-Identifier: MIT
//
// The embedder (core/rt's bridge, or a library that dispatches services) fills AudiohostHost with what audio-host needs
// from outside: guest memory, kernel events, thread names, settings, log. audio-host calls nothing else outside
// itself. The IPC calls take the request / response shape every service library of the framework uses, so an embedder
// copies its own request in and the response out (same field layout).
#ifndef AUDIOHOST_H
#define AUDIOHOST_H
#include <stddef.h>
#include <stdint.h>
#include "audiohost_out.h"

#if defined(_WIN32)
#  define AUDIOHOST_API
#else
#  define AUDIOHOST_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

// ---- versions (CONTRACTS section 1). Not frozen before v0.3.0.
#define AUDIOHOST_VERSION_MAJOR 0
#define AUDIOHOST_VERSION_MINOR 3
#define AUDIOHOST_VERSION_PATCH 0
// The library version is NXGLUE_ABI (nxglue_abi.h, S2L F2): AudiohostConfig.abi and AudiohostHost.abi carry it.
#include "nxglue_abi.h"

#define AUDIOHOST_OK                0
#define AUDIOHOST_E_INVALID        -1   // NULL argument, size below the version-1 size, bad value
#define AUDIOHOST_E_ABI            -2   // AudiohostConfig.abi or AudiohostHost.abi is not NXGLUE_ABI
#define AUDIOHOST_E_NO_MEMORY      -3
#define AUDIOHOST_E_NOT_FOUND      -5   // unknown object id, or not one of audio-host's services

#define AUDIOHOST_LOG_ERROR 0
#define AUDIOHOST_LOG_WARN  1
#define AUDIOHOST_LOG_INFO  2
#define AUDIOHOST_LOG_DEBUG 3

#define AUDIOHOST_HAS(s, T, field) ((s)->size >= offsetof(T, field) + sizeof(((T *)0)->field))

typedef struct AudiohostInstance AudiohostInstance;

// What audio-host needs from outside. Required: g2h. The rest may be NULL (no log, no events, no names; settings then
// come from the environment: AUDIOHOST_<X>, then <prefix>_<X>).
typedef struct AudiohostHost {
    uint32_t size, abi;                                         // sizeof(AudiohostHost), NXGLUE_ABI
    void *ctx;
    void (*log)(void *ctx, int level, const char *msg);
    void *(*g2h)(void *ctx, uint64_t guest_addr, uint64_t size, int write);   // NULL = not mapped
    void (*os_write)(void *ctx, uint64_t guest_addr, uint64_t size);         // before the library writes guest pages
    uint32_t (*event_create)(void *ctx, uint32_t *readable_handle);          // an event id (0 = failure)
    void (*event_signal)(void *ctx, uint32_t event_id);
    void (*thread_name)(void *ctx, const char *name);                        // names the library's timer threads
    // A setting by its AUDIOHOST_<X> name (src/settings/settings.tsv); NULL = unset. The embedder decides the sources
    // and their order (environment, ini, its own older names).
    const char *(*setting)(void *ctx, const char *name);
} AudiohostHost;


typedef struct AudiohostConfig {
    uint32_t size, abi;                  // sizeof(AudiohostConfig), NXGLUE_ABI
    const AudiohostHost *host;           // required; copied at create
    uint32_t guest_abi;                  // 0 = LP64, 1 = ILP32 (recorded; the services read no pointer-width fields)
    uint32_t flags;                      // none yet; unknown bits are AUDIOHOST_E_INVALID
    const char *settings_prefix;         // the embedder's env prefix; NULL = AUDIOHOST_ names only
    AudiohostOut *out;                   // NULL = the null output (silent; real-time pacing). Kept, not copied
    const AudiohostClock *clock;         // NULL = the POSIX clock (audiohost_out.h). Kept, not copied
    uint64_t work_buffer;                // profile value: audren:u GetWorkBufferSize bytes; 0 = 0x200000
} AudiohostConfig;

// The request / response of one IPC message to an audio-host object (the framework's shape).
typedef struct AudiohostBuf { uint64_t addr, size; } AudiohostBuf;
typedef struct AudiohostReq {
    uint32_t size, type, cmd;
    const uint8_t *data;
    uint32_t data_size;
    uint64_t pid;
    uint32_t copy_handles[8], move_handles[8];
    int ncopy, nmove;
    AudiohostBuf x[8], a[8], b[8], c[8];
    int nx, na, nb, nc;
} AudiohostReq;
typedef struct AudiohostResp {
    uint32_t size, result;
    uint8_t data[0x200];
    uint32_t data_size;
    uint32_t copy_handles[8], move_handles[8];
    int ncopy, nmove;
    uint32_t objects[8];                 // audio-host object ids of new objects
    int nobjects;
} AudiohostResp;

AUDIOHOST_API const char *audiohost_version_string(void);   // "audio-host 0.3.0 abi <NXGLUE_ABI> (<rev>)"
AUDIOHOST_API int audiohost_create(const AudiohostConfig *cfg, AudiohostInstance **out);
AUDIOHOST_API void audiohost_destroy(AudiohostInstance *inst);
// Reset (an in-place reboot): every renderer, audio out and decoder stops and every object leaves the table.
AUDIOHOST_API void audiohost_reset(AudiohostInstance *inst);
// "audren:u", "audout:u", "hwopus": a service root object id; 0 = not one of audio-host's services. Ids are never reused.
AUDIOHOST_API uint32_t audiohost_service_open(AudiohostInstance *inst, const char *name);
AUDIOHOST_API int audiohost_object_request(AudiohostInstance *inst, uint32_t object, const AudiohostReq *req, AudiohostResp *resp);
AUDIOHOST_API void audiohost_object_release(AudiohostInstance *inst, uint32_t object);

// Live controls, any thread. AUDIOHOST_SET_REVERB: 0 = reverb effects pass through (the player's menu switch).
#define AUDIOHOST_SET_REVERB 1u
AUDIOHOST_API int audiohost_set(AudiohostInstance *inst, uint32_t what, int64_t value);
AUDIOHOST_API int audiohost_get(AudiohostInstance *inst, uint32_t what, int64_t *value);

// Test seam: swap the output and clock of a live instance (fakes; before any object is opened). Not for ports.
AUDIOHOST_API void audiohost_test_set_out(AudiohostInstance *inst, AudiohostOut *out, const AudiohostClock *clock);

#ifdef __cplusplus
}
#endif
#endif
