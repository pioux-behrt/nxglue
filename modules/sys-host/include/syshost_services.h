// sys-host: the Horizon services every title opens, answered by the library (CONTRACTS 4.17; proposal
// sys-host/20261130-template-services). Not part of SYSHOST_ABI: its own version below (additive, like syshost_paths.h).
//
// IPC level (syshost_service_open / syshost_object_request, served through core/rt's provider): acc:u0, appletOE, apm,
// lm, fsp-srv, hid, hid:sys, set, set:sys, time:u, time:a, time:s, pctl, pctl:s, pctl:a, pctl:r, aoc:u, caps:u, caps:su,
// nim:eca, and (version 3, only when a list names "mii") mii:u, mii:e. Was every port's runtime/services/ (acc.c, am.c, fs.c, hid_set.c, misc.c, time.c: 14 copies).
// Symbol level: the vsync event of nn::vi (syshost_vsync_event; the guest call that attaches it is the port link's).
//
// On or off (developer list id NXGLUE_DEBUG_TEST=services): auto (default) = on when the port called
// syshost_services_setup with port_services 0 (a port with no service copies of its own), else off; on / off force
// it; a list (version 2: "acc,nfp") turns on only the families it names: acc, am (appletOE apm lm), fs (fsp-srv),
// hid (hid hid:sys), set (set set:sys), time (time:u/a/s), pctl (pctl pctl:s/a/r), aoc, caps (caps:u caps:su), nim,
// btm, nfp (the amiibo reader, syshost_nfp.h) and mii (version 3: mii:u mii:e, no Miis); "on" includes neither nfp
// nor mii. A service name of the table selects its
// family. Off, syshost_service_open answers 0 for these names, exactly as before (the port keeps its own answers). On, a
// port's own entry for a name still wins: core/rt looks the port up first (core/rt CONTRACTS 7), and logs it as a
// shadow: a port that still answers some of these itself selects only the families it does not.
// The value: NXGLUE_DEBUG_TEST=services (environment, then the profile file's [hos] services), else the port's own value
// (syshost_services_select; core/rt's bridge passes NxrtHosBridgeConfig.services), else auto.
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_SERVICES_H
#define SYSHOST_SERVICES_H
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)
#include "syshost.h"
#ifdef __cplusplus
extern "C" {
#endif


struct SyshostRomfs;
// What the services need from the port (copied; every hook optional, any thread).
typedef struct SyshostServicesConfig {
    uint32_t size;                        // sizeof(SyshostServicesConfig)
    uint32_t port_services;               // services the port answers itself (its own table / section entries)
    uint64_t title_id;                    // the program id (aoc:u GetAddOnContentBaseId = title_id + 0x1000)
    const char *display_version;          // am GetDisplayVersion ("1.0.0"; NULL: "1.0.0"); copied
    void *ctx;                            // passed to every hook
    // fsp-srv OpenDataStorageByCurrentProcess: the game's RomFS (the port's mods as layers). Called once per boot, on
    // first use; NULL result (why set): the storage open fails with the fs "not found" result. NULL hook: no RomFS.
    struct SyshostRomfs *(*romfs_open)(void *ctx, char *why, size_t why_size);
    // ISelfController Exit (the game asked to quit): the port's quit sequence. NULL: the process exits (0).
    void (*quit)(void *ctx, const char *why);
    // hid SendVibrationValue(s): handle as GetVibrationDeviceHandles encodes it (0x03 << 24 | npad id << 8 | position)
    void (*vibration)(void *ctx, uint32_t handle, float amp_low, float amp_high);
    // ---- version 4 (appended; a smaller size reads these as 0 / NULL). Game-data completeness (the port's profile
    // values; was each port's services/fs.c rom_index): when the game's RomFS has fewer than romfs_files_min files at
    // its first open, the library logs and shows (SyshostPlatConfig.show_fatal, else stderr) "The game files are
    // incomplete: their romfs has N files, <romfs_expected>.\n\nThis is probably the romfs of an update (it holds only
    // the files the update changes). <romfs_extract>\n\nThen delete the folder "extracted" in <data root> and start
    // <app_name> again: the setup asks for the game files again." and exits with SYSHOST_EXIT_NO_GAMEDATA (3,
    // syshost_setup.h). 0: no check. The strings are copied at setup; NULL: a neutral text.
    uint32_t romfs_files_min;
    uint32_t reserved4;                   // 0
    const char *romfs_expected;           // "Example Game 1.0.0's has 1,234 (2.0 GB)"
    const char *romfs_extract;            // "Extract the base game, version 1.0.0, without updates."
    const char *app_name;                 // "example-recomp" (NULL: SyshostPlatConfig.app_name)
    // File-opened observer: called on the RomFS IStorage Read path with the RomFS path of the file the read starts in,
    // each time that file changes (the game opening its next file). Any guest thread, never two at once. NULL: none.
    // The setting SYSHOST_LOG_FILES (<prefix>_LOG_FILES) logs the same as "[fs] read <path>" either way.
    void (*romfs_file)(void *ctx, const char *path);
} SyshostServicesConfig;

// After syshost_create (and after each syshost_reset nothing needs repeating). 1 = the services are on, 0 = off,
// SYSHOST_E_INVALID (cfg NULL or size too small).
SYSHOST_API int syshost_services_setup(SyshostInstance *inst, const SyshostServicesConfig *cfg);
SYSHOST_API int syshost_services_on(const SyshostInstance *inst);   // 1 on (any IPC family), 0 off (also before setup)
// Version 4: the defaults for the hooks a port leaves NULL (romfs_open, quit, vibration; called with d->ctx), set by
// the layer that links the libraries (core/rt's bridge: the game folder's RomFS with the mods, input-host's vibration
// router), so a port that sets none of them still boots and rumbles. Only those three hooks and ctx of d are read
// (the version-1 size is enough); NULL d clears them. Before or after syshost_services_setup. SYSHOST_OK,
// SYSHOST_E_INVALID (inst NULL, d too small).
SYSHOST_API int syshost_services_defaults(SyshostInstance *inst, const SyshostServicesConfig *d);
// Version 2: the port's own services value (its profile; "on", "off", "auto" or a list as above; NULL or "" = none):
// used when the setting NXGLUE_DEBUG_TEST=services is not set. Before or after setup, before the game opens services.
// 1 = some IPC family on, 0 = none, SYSHOST_E_INVALID (inst NULL, list 128 bytes or longer).
SYSHOST_API int syshost_services_select(SyshostInstance *inst, const char *list);

// The display's vsync event (60 Hz, the library's timer on the back-end clock): a readable handle for the guest
// (nn::vi::GetDisplayVsyncEvent). The same event for the whole boot (made on the first call; a reset forgets it).
// SYSHOST_OK, *readable set; SYSHOST_E_INVALID; SYSHOST_E_NOT_FOUND (the host table makes no events).
SYSHOST_API int syshost_vsync_event(SyshostInstance *inst, uint32_t *readable);

#ifdef __cplusplus
}
#endif
#endif
