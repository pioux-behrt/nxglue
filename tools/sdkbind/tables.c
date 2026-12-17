// tools/sdkbind/tables.c: the libraries whose SDK tables sdkbind reads. One entry per -host library that has rows;
// audio-host (its own module) has its own accessor. SPDX-License-Identifier: MIT
#include "sdkbind.h"
#include "syshost_sdk.h"
#include "audiohost_sdk.h"

const SdkbindLib sdkbind_libs[] = {
    {"sys-host", syshost_sdk_table, syshost_sdk_families},
    {"audio-host", audiohost_sdk_table, audiohost_sdk_families},
};
const uint32_t sdkbind_nlibs = sizeof sdkbind_libs / sizeof sdkbind_libs[0];
