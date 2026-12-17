// sys-host: the account applets' answers (2026-11-17). The one local user, the user
// picker (psel) and the user creator, at symbol level: a port binds the SDK functions it hooks (names below) and calls
// these, so no port waits on a library applet that never answers. No instance, no Horizon calls, no guest memory: the
// port copies the 16 bytes where the guest asked. Not part of SYSHOST_ABI (its own version below), as syshost_savebak.h.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)

#if defined(_WIN32)
#  define SYSHOST_ACCOUNT_API
#else
#  define SYSHOST_ACCOUNT_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif


// The SDK functions a port hooks for these answers (Itanium names, as the ports' HLE tables spell them).
//   nn::account::ShowUserSelector(nn::account::Uid *, const nn::account::UserSelectionSettings &)
#define SYSHOST_ACCOUNT_SYM_SHOW_USER_SELECTOR "_ZN2nn7account16ShowUserSelectorEPNS0_3UidERKNS0_21UserSelectionSettingsE"
//   nn::account::ShowUserCreator()
#define SYSHOST_ACCOUNT_SYM_SHOW_USER_CREATOR "_ZN2nn7account15ShowUserCreatorEv"

// which applet a call answers
#define SYSHOST_ACCOUNT_USER_SELECTOR 1u  // the user picker: the local user is chosen (result 0, uid written)
#define SYSHOST_ACCOUNT_USER_CREATOR  2u  // the user creator: skipped (result 0; the local user exists)

// The one local user: the same 16 bytes every gfx-host port's acc service has answered since the LAS Recomp lineage
// (the LAS Recomp lineage's 8-letter name in ASCII, then 01 .. 01), so a save made before this header keeps its user. Never zero (the SDK's invalid Uid).
SYSHOST_ACCOUNT_API void syshost_account_local_user(uint8_t uid[16]);

// The answer for one applet. uid: where the chosen user goes (USER_SELECTOR; may be NULL when the guest gave none,
// ignored for USER_CREATOR). Returns the guest's nn::Result: 0 for both known applets; for any other value
// SYSHOST_ACCOUNT_E_UNKNOWN (uid untouched). log: optional, one line per call ("[account] user selector: the local
// user"); NULL = quiet.
#define SYSHOST_ACCOUNT_E_UNKNOWN 0xffffffffu
SYSHOST_ACCOUNT_API uint32_t syshost_account_applet(uint32_t which, uint8_t *uid,
                                                    void (*log)(void *user, const char *line), void *user);

#ifdef __cplusplus
}
#endif
