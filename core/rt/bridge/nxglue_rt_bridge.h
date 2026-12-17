// The bridge from core/rt to the system-service modules (libnxglue_rt_bridge.a). The only part of core/rt that
// includes and links sys-host and input-host (layer rt-bridge); libnxglue_rt.a stays free of them.
// sys-host: one instance per process, its SyshostHost implemented on the runtime's kernel (guest memory from the HLE
// heap, kernel events, shared memory, blocking), its services registered as an IPC provider (CONTRACTS 7).
// input-host: no IPC side yet (the first cut is empty).
// SPDX-License-Identifier: MIT
#pragma once
#include "syshost.h"
#include "syshost_romfs.h"
#include "audiohost.h"
#include "audiohost_out.h"
#include "nxglue_rt.h"

#ifdef __cplusplus
extern "C" {
#endif

// The bridge configs carry NXGLUE_ABI (S2L F2); fields added later are read by size.
typedef struct NxrtHosBridgeConfig {
    uint32_t size, abi;                          // sizeof(NxrtHosBridgeConfig), NXGLUE_ABI
    const char *settings_prefix;                 // the port's settings prefix (sys-host reads <prefix>_<X>)
    uint32_t guest_abi, reserved0;               // SYSHOST_GUEST_*
    const void *reserved_sink;                   // ignored (lib-rename F5: was audio_sink; audio comes from nxrt_bridge_audio_init)
    uint64_t reserved_work;                      // ignored (lib-rename F5: was audren_work_buffer)
    void *ctx;
    // optional, before each request to a sys-host object (object: its interface name, e.g. "IAudioRenderer"):
    // the place to apply a menu value sys-host reads at that call
    void (*before_request)(void *ctx, SyshostInstance *inst, const char *object, uint32_t cmd);
    // ---- ABI 5 (appended; a smaller size reads as NULL / 0). The port's profile values for sys-host (its settings
    // NXGLUE_DEBUG_TEST=services, environment then nxglue.profile [hos], still wins; nfp is the port's alone):
    const char *services;                        // syshost_services_select: "on", "off", "auto" or a list ("acc,nfp"); NULL: none (auto)
    uint32_t nfp, reserved1;                     // syshost_nfp_setup enable: 1 = the amiibo reader on (tag folder: sys-host's default)
} NxrtHosBridgeConfig;

// audio-host (ABI 2): after nxrt_init and BEFORE nxrt_bridge_hos_init, once per process: the audio-host instance, its
// host table on the kernel; nxrt_bridge_hos_init then hands it to sys-host (SyshostConfig.audio), which forwards the
// audio services to it. Without it sys-host makes its own, silent.
typedef struct NxrtAudioBridgeConfig {
    uint32_t size, abi;                          // sizeof(NxrtAudioBridgeConfig), NXGLUE_ABI
    const char *settings_prefix;                 // audio-host reads AUDIOHOST_<X>, then <prefix>_<X>
    uint32_t guest_abi, reserved0;
    AudiohostOut *out;                           // the output: audiohost_out_get(<the port's AudiohostOutput>); NULL = silent
    uint64_t work_buffer;                        // profile value: audren:u GetWorkBufferSize (0: audio-host's default)
    // The audio-port config (additive by size, no NXRT_BRIDGE_ABI step; a config that ends at work_buffer is as before).
    // With out NULL and backend set, the bridge makes audio-host's library output (audiohost_out_create) itself and
    // owns the port's audio glue: the saved Audio output choice and the menu Volume at create, again at
    // nxrt_bridge_audio_apply (the port calls it once its settings are read, NXRT_BOOT_LOADED) and live before each
    // IAudioRenderer RequestUpdate (cmd 4 / 10: Volume, the reverb switch, a changed device). The port keeps values.
    const AudiohostOutBackend *backend;          // e.g. audiohost_out_backend_sdl(); NULL (with out NULL) = silent
    const char *data_root;                       // the output's calibration cache folder (NULL: no cache)
    void *port_ctx;                              // for the three getters
    const char *(*audio_device)(void *ctx);      // the saved Audio output choice (NULL / "" = the OS default); NULL getter = ""
    uint32_t (*volume_percent)(void *ctx);       // the menu Volume, percent (0 = muted); NULL getter = 100
    int (*reverb)(void *ctx);                    // the menu reverb switch (0 = effects pass through); NULL getter = untouched
} NxrtAudioBridgeConfig;
NxrtErr nxrt_bridge_audio_init(const NxrtAudioBridgeConfig *cfg);
AudiohostInstance *nxrt_bridge_audio(void);      // NULL before nxrt_bridge_audio_init
// The bridge-made output (config.backend; NULL when the port gave config.out or none). Any thread.
AudiohostOutput *nxrt_bridge_audio_output(void);
void nxrt_bridge_audio_apply(void);              // the getters' device and Volume now (after the port's settings load)
void nxrt_bridge_audio_select(const char *name); // the Audio output row's choice ("" = the display's device, "system" = the OS default)
// The display that shows the game window (SDL's display name; "" = not known): the default Audio output follows it.
void nxrt_bridge_audio_display(const char *display);
// The Audio output row's choices: the playback devices of the moment (audiohost_out_devices); 0 without an output.
uint32_t nxrt_bridge_audio_devices(const char **names, uint32_t cap);
void nxrt_bridge_audio_shutdown(void);           // tests: after nxrt_bridge_hos_shutdown

// After nxrt_init, once per process: creates the instance and registers it as a provider. The instance lives
// for the process; a teardown resets it (syshost_reset) after the port's reset hooks and drops this boot's events.
NxrtErr nxrt_bridge_hos_init(const NxrtHosBridgeConfig *cfg);
SyshostInstance *nxrt_bridge_hos(void);          // NULL before nxrt_bridge_hos_init
const SyshostHost *nxrt_bridge_sys_host(void);   // the host table given to sys-host (tests)
void nxrt_bridge_hos_shutdown(void);             // tests: destroy the instance (no guest thread running)

// sys-host's guest thread services (SyshostSync, for its nn::os SDK rows) on this kernel: each entry is the SVC
// through nxrt_svc. nxrt_bridge_hos_init gives it to its instance; a port that registers sys-host's rows without
// an instance gives it to sys-host's process default (syshost_set_sync(NULL, &s)). bridge/sync.c.
struct SyshostSync;
void nxrt_bridge_sync(struct SyshostSync *out);
// The game's RomFS: sys-host's virtual image of the extracted romfs/ folder, with core/rt's applied mods (nxrt_mods)
// as its mod layers in list order; tallies each mod's replaced / added / skipped files (NxrtModInfo). max_fds as
// SyshostRomfsOpen.max_fds (0: auto). NULL on failure, why set. syshost_romfs_close frees it. bridge/romfs.c.
SyshostRomfs *nxrt_bridge_romfs_open(const char *folder, uint32_t max_fds, char *why, size_t why_size);
// ABI 4: the same for a game folder (exefs/, romfs/, gamedata.src): the base is what sys-host's
// syshost_gamedata_open picks (env NXGLUE_GAMEDATA, then gamedata.src, then romfs/; CONTRACTS sys-host
// 4.15). note (may be NULL): "" or one line when it fell back to romfs/ (log it).
SyshostRomfs *nxrt_bridge_gamedata_open(const char *data_root, const char *settings_prefix, uint32_t max_fds,
                                        char *note, size_t note_size, char *why, size_t why_size);
// The same with one more folder as the TOP layer, above the mods (index 0, named top_name; NULL / "": none, as above).
// For a run-scoped folder of the caller's (core/port: the armed warp's generated files, CONTRACTS core/port 6.4); it is
// not a mod: no tally, not on the Mods page. Additive, no NXRT_BRIDGE_ABI step (a new call).
SyshostRomfs *nxrt_bridge_gamedata_open_top(const char *data_root, const char *settings_prefix, const char *top,
                                            const char *top_name, uint32_t max_fds, char *note, size_t note_size,
                                            char *why, size_t why_size);
// The library's data mods list (bridge/mods.c; core-rt/20261206-mods-page): sys-host's scan (syshost_mods.h) with the
// run's facts, so no port calls syshost_mods_scan or builds the Mods page itself. The port opts in once
// (nxrt_bridge_mods_init, any time before the first use); the scan runs on the first call that needs the list (after
// the data root and the main module are known) with the folder <data root>/mods, the profile's title id, main's build
// id, NXMOD_API, the tier SYSHOST_MODS_PROFILE (the library constant NXGLUE_DEBUG_TEST=mods_tier, default data; the Mods
// page's tier row wins) and the values below. The list lives for the process. Without nxrt_bridge_mods_init every call answers
// NULL / 0 (no scan, no page). Additive, no NXRT_BRIDGE_ABI step (new calls only).
typedef struct NxrtModsConfig {
    uint32_t size, reserved0;                    // sizeof(NxrtModsConfig); a shorter struct reads its tail as 0
    const char *settings_prefix;                 // unused since S2L F1c (no port alias of the mods tier); kept for the layout
    const char *state_dir;                       // mods-state.ini's folder (the player's settings file's); NULL: the data root
} NxrtModsConfig;
NxrtErr nxrt_bridge_mods_init(const NxrtModsConfig *cfg);   // NXRT_E_STATE once the list is made
struct SyshostMods *nxrt_bridge_mods(void);      // the list (scan on first use); NULL: not opted in, or the scan failed
const char *nxrt_bridge_mods_dir(void);          // the mods folder (NULL without a list)
uint32_t nxrt_bridge_mods_layers(void);          // the enabled mods that change files this run (0: the game's own files)
// The Mods page: sys-host's list (syshost_mods_settings: tier, folder, one row per mod; a change applies at the next
// start) for the menu (gfxhost_menu_add_settings). The library default window adds it; NULL without a list.
struct SetdescList;
const struct SetdescList *nxrt_bridge_mods_page(void);
// The movie binder's player input (shape entry-defaults e; bridge/movie_input.c): what binders/nxglue_rt_movie.h
// answers sys-host's movie player (SyshostMovieHost.buttons / .press_plus / .movie_audio) when the port defines no
// NXRT_MOVIE_BUTTONS / NXRT_MOVIE_PRESS_PLUS / NXRT_MOVIE_AUDIO of its own (those stay overrides). The core/port default
// entry fills it once its input-host instance exists (player 1's buttons in guest HID bit order, a Plus press =
// input-host inject for 10 frames, sys-host's [audio] movie_audio row), so a binder never calls core/port. Any thread
// reads it; set it on the main thread before the game's first movie (a later call replaces it; NULL clears it).
// Additive, no NXRT_BRIDGE_ABI step (new calls only).
typedef struct NxrtMovieInput {
    uint32_t size, reserved0;                    // sizeof(NxrtMovieInput); a shorter struct reads its tail as NULL
    void *ctx;
    uint64_t (*buttons)(void *ctx);              // buttons held now, guest HID bits (bit 0 A, 1 B, 10 Plus); NULL: none
    void (*press_plus)(void *ctx);               // press Plus for the game (the skip); NULL: none
    int (*movie_audio)(void *ctx);               // the player's Movie audio row: 0 off; NULL: on
} NxrtMovieInput;
NxrtErr nxrt_bridge_movie_input_set(const NxrtMovieInput *in);   // NXRT_E_ARG: size < 4
const NxrtMovieInput *nxrt_bridge_movie_input(void);             // NULL until set

#ifdef __cplusplus
}
#endif
