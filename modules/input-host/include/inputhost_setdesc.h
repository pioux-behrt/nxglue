// include/inputhost_setdesc.h: input-host's menu rows (inputhost_menu_rows, CONTRACTS 1.7) as one shared settings
// list (settings_desc.h, version 1: owner "inputhost", section "input", page "controls"), for a port whose settings
// aggregator and menu take such lists. Optional: a port may read inputhost_menu_rows itself.
// settings_desc.h is vendored byte-identical from the graphics library (tools/vendored.sha256).
//  - inputhost_setdesc_static: every row (no gating), no instance, no callbacks: register it with the aggregator's
//    tables before the ini is read, so the keys stay valid whether or not a row shows.
//  - inputhost_setdesc_list: the same items with callbacks onto the instance's settings; its state() hides
//    (available = 0) the rows inputhost_menu_rows does not list for this instance (the pointer gate) and locks the
//    ones the environment set. Item id = the setting's inputhost_setting_info index.
// One layout per process: the lists live in static storage, built at the first call (both calls must pass the
// same layout). Not thread-safe before that first call returns.
// SPDX-License-Identifier: MIT
#pragma once
#include "inputhost.h"
#include "settings_desc.h"

#ifdef __cplusplus
extern "C" {
#endif

const SetdescList *inputhost_setdesc_static(const InputhostLayout *layout);
const SetdescList *inputhost_setdesc_list(InputhostInstance *ih, const InputhostLayout *layout);

#ifdef __cplusplus
}
#endif
