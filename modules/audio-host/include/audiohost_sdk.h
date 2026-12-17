// audio-host: the SDK API table (CONTRACTS 8). SPDX-License-Identifier: MIT
// Rows (include/nx_sdk_row.h, the format every -host library shares) for the console SDK functions audio-host
// implements at the API level: a port's build binds them in place of the lifted SDK code (tools/sdkbind) and its
// runtime calls the row through the generated thunk. Guest memory is reached only through NxSdkEnv.
#ifndef AUDIOHOST_SDK_H
#define AUDIOHOST_SDK_H
#include <stdint.h>
#include "nx_sdk_row.h"
#include "nxglue_abi.h"
#ifdef __cplusplus
extern "C" {
#endif
#ifndef AUDIOHOST_SDK_API
#define AUDIOHOST_SDK_API __attribute__((visibility("default")))
#endif
#define AUDIOHOST_SDK_FN(family, tier, mangled, sig, fn) NX_SDK_ROW(family, tier, mangled, sig, fn)
AUDIOHOST_SDK_API const NxSdkRow *audiohost_sdk_table(uint32_t *count);
AUDIOHOST_SDK_API const NxSdkFamily *audiohost_sdk_families(uint32_t *count);
// Host decoders the codec.opus rows hold (side table keyed by the guest work buffer): live count, and the total
// since start. For tests and logs.
AUDIOHOST_SDK_API uint32_t audiohost_sdk_opus_decoders(uint64_t *created_total);
#ifdef __cplusplus
}
#endif
#endif
