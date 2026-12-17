// sys-host: the amiibo / NFC reader (nfp:user, nfc:user), proposal prop/main/nfp (2026-11-17). docs/NFP.md.
// Default OFF: a port turns it on with its profile value (nfp=1) through syshost_nfp_setup, or nfp in its services
// list (a port value: no environment name, owner 12-06). Off (version 2): while the library services are on (syshost_services.h, any family), both
// names are answered as a console with no reader (Initialize ok, ListDevices 0 devices, device calls 64 "device not
// found", events never signalled), so a game that calls nn::nfp at boot needs no switch; with the services off,
// syshost_service_open answers 0 for both names and the port keeps its own answers, as in version 1.
// Keyless: a tag is a file the player supplies (a raw NTAG215 dump .bin, or an .amiibo text file with the 8-byte
// amiibo id). Only the fields a tag stores in the clear are read (UID, amiibo id, write counter); nothing is decrypted
// and no key is used or wanted. The game's own application area is kept in a sidecar file next to the tag
// ("<tag>.appdata", sys-host's own format), never written into the dump.
// Not part of SYSHOST_ABI (its own version below), like syshost_savebak.h.
// Design references (credited in THIRD_PARTY.md): the command table and the device state machine follow Ryujinx's
// nfp service (MIT); the clear-field keyless reader follows ACNHRecomp's amiibo reader (MIT). New code, no file copied.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)
#include "syshost.h"

#ifdef __cplusplus
extern "C" {
#endif


// Device states as the game sees them (GetDeviceState)
#define SYSHOST_NFP_INITIALIZED   0u
#define SYSHOST_NFP_SEARCHING     1u
#define SYSHOST_NFP_TAG_FOUND     2u
#define SYSHOST_NFP_TAG_REMOVED   3u
#define SYSHOST_NFP_TAG_MOUNTED   4u
#define SYSHOST_NFP_UNAVAILABLE   5u
#define SYSHOST_NFP_FINALIZED     6u

#define SYSHOST_NFP_NAME_MAX 128          // a tag file name (no folder), NUL included
#define SYSHOST_AMIIBO_APP_AREA 0xD8u     // application area bytes

// The port's profile values. Call once after syshost_create, before the game opens services (any thread).
typedef struct SyshostNfpConfig {
    uint32_t size;                        // sizeof(SyshostNfpConfig)
    uint32_t enable;                      // the profile value nfp: 0 off (the default), 1 on
    const char *dir;                      // the tag folder; NULL = "amiibo" (relative to the working folder). NXGLUE_AMIIBO_DIR wins
} SyshostNfpConfig;
SYSHOST_API int syshost_nfp_setup(SyshostInstance *inst, const SyshostNfpConfig *cfg);

// One tag file, parsed (no instance needed).
#define SYSHOST_AMIIBO_SRC_DUMP 1u        // a raw NTAG215 dump: UID, amiibo id and write counter from the clear pages
#define SYSHOST_AMIIBO_SRC_ID   2u        // an .amiibo text file: the amiibo id (16 hex digits), optional UID (14 hex digits)
typedef struct SyshostAmiibo {
    uint32_t size;                        // sizeof(SyshostAmiibo)
    uint32_t source;                      // SYSHOST_AMIIBO_SRC_*
    uint8_t id[8];                        // the amiibo id as stored on the tag: character (2, big-endian), variant, type, model (2, big-endian), series, 0x02
    uint8_t uid[10];
    uint32_t uid_len;                     // 7 for an NTAG215
    uint32_t write_counter;
} SyshostAmiibo;
// bytes / n: the file's contents; name: its file name (an id file without a UID gets one derived from the name; NULL
// = ""). E_INVALID: neither form (a dump with a bad UID check byte or magic, a text file without an id).
SYSHOST_API int syshost_amiibo_parse(const void *bytes, size_t n, const char *name, SyshostAmiibo *out);

// Put a tag on the reader: a file name in the tag folder or a path; NULL or "" takes the tag off (the game sees
// TagRemoved and its deactivate event when the tag was found or mounted). E_NOT_FOUND: no such file; E_INVALID: not a
// tag file (the reader keeps its old tag). Any thread (the port's menu row or hotkey).
SYSHOST_API int syshost_nfp_place(SyshostInstance *inst, const char *name_or_path);
// The hotkey: the next tag of the folder (sorted by name), after the last none; *placed gets the name ("" = none).
// placed may be NULL. E_NOT_FOUND: the folder has no tag files.
SYSHOST_API int syshost_nfp_cycle(SyshostInstance *inst, char *placed, uint32_t n);
// Tag k of the folder (sorted by name, .bin and .amiibo files): its name. E_NOT_FOUND past the last.
SYSHOST_API int syshost_nfp_list(SyshostInstance *inst, int k, char *name, uint32_t n);

typedef struct SyshostNfpStatus {
    uint32_t size;                        // in: sizeof(SyshostNfpStatus)
    uint32_t enabled;                     // the reader exists for the game (profile value / services list)
    uint32_t state;                       // the device state the game would read (SYSHOST_NFP_*); UNAVAILABLE before Initialize
    uint32_t placed;                      // a tag is on the reader
    char name[SYSHOST_NFP_NAME_MAX];      // its file name
    SyshostAmiibo tag;                    // its fields (when placed)
} SyshostNfpStatus;
SYSHOST_API int syshost_nfp_status(SyshostInstance *inst, SyshostNfpStatus *out);

#ifdef __cplusplus
}
#endif
