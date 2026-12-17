// include/syshost_setdesc.h: sys-host's menu rows (syshost_menu_rows, CONTRACTS 6.1) as shared settings lists
// (settings_desc.h, version 1): owner "syshost", one list per section: "audio" (page "audio") and "system" (page
// "system"), for a port whose settings aggregator and menu take such lists. Optional: a port may read the rows itself.
// settings_desc.h is vendored byte-identical from the graphics library (tools/vendored.sha256, make vendor-check).
//  - syshost_setdesc_static(section): every row, no instance, no callbacks: register it before the ini is read.
//  - syshost_setdesc_list(inst, section): the same items with callbacks onto the instance's values (syshost_menu_get
//    / _set); state() locks the rows the environment set. Item id = the row's `setting`.
//  - syshost_setdesc_audio_devices(fn, user): the port's playback device names for the Audio output row's choices
//    (choice 0 is always "Display (default)", text "": the display's device; choice 1 "System default", text
//    "system"); without it the row offers only those two.
// The lists live in static storage, built at the first call. Not thread-safe before that first call returns.
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_SETDESC_H
#define SYSHOST_SETDESC_H
#include "syshost.h"
#include "settings_desc.h"

#ifdef __cplusplus
extern "C" {
#endif

SYSHOST_API const SetdescList *syshost_setdesc_static(int section);
SYSHOST_API const SetdescList *syshost_setdesc_list(SyshostInstance *inst, int section);
SYSHOST_API void syshost_setdesc_audio_devices(uint32_t (*names)(void *user, const char **out, uint32_t cap), void *user);

#ifdef __cplusplus
}
#endif
#endif
