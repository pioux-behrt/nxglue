// src/sdk/table.c: syshost_sdk_table, syshost_sdk_families, syshost_set_sync (CONTRACTS 4.9). SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"
#include "sdk_internal.h"

#define SDK_MAX_ROWS 2048
static NxSdkRow g_rows[SDK_MAX_ROWS];
static uint32_t g_nrows;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

typedef const NxSdkRow *(*RowsFn)(uint32_t *count);
static const RowsFn g_parts[] = { syshost__sdk_util_rows, syshost__sdk_os_rows, syshost__sdk_zlib_rows, syshost__sdk_account_rows, syshost__sdk_image_rows };

static void build(void) {
    for (size_t p = 0; p < sizeof g_parts / sizeof g_parts[0]; p++) {
        uint32_t n = 0;
        const NxSdkRow *r = g_parts[p](&n);
        for (uint32_t i = 0; i < n && g_nrows < SDK_MAX_ROWS; i++) g_rows[g_nrows++] = r[i];
    }
}
const NxSdkRow *syshost_sdk_table(uint32_t *count) {
    pthread_once(&g_once, build);
    if (count) *count = g_nrows;
    return g_rows;
}

// L0 families have no closure (type NULL); L1 / L2 families name their mangled state type.
static const NxSdkFamily g_families[] = {
    { "util", NX_SDK_L0, 0u, NULL },
    // nn::os sync (src/sdk/os.c): L2, the SDK's own structs in guest memory. type = the mangled fragment every
    // member's name carries (nn::os is a substitution inside a name, so the fragment starts at the type's length).
    { "os.ics", NX_SDK_L2, 0u, "36InternalCriticalSectionImplByHorizon" },
    { "os.icv", NX_SDK_L2, 0u, "38InternalConditionVariableImplByHorizon" },
    // (os.mutex: partial-ok, design 2.3. Other libraries take a MutexType * as a parameter, so the fragment also
    // names functions that only use a mutex; the family state is guest bytes that lifted members share safely.)
    { "os.mutex", NX_SDK_L2, NX_SDK_F_PARTIAL_OK, "9MutexTypeE" },
    { "os.condvar", NX_SDK_L2, 0u, "21ConditionVariableTypeE" },
    { "os.sdkmutex", NX_SDK_L2, 0u, "12SdkMutexType" },
    { "os.sdkrmutex", NX_SDK_L2, 0u, "21SdkRecursiveMutexType" },
    { "os.sdkcondvar", NX_SDK_L2, 0u, "24SdkConditionVariableType" },
    { "os.lightevent", NX_SDK_L2, 0u, "14LightEventTypeE" },
    { "os.barrier", NX_SDK_L2, 0u, "11BarrierTypeE" },
    { "zlib.inflate", NX_SDK_L0, 0u, NULL },
    { "zlib.check", NX_SDK_L0, 0u, NULL },
    // nn::account queries (src/sdk/account.c): the one local user's answers; no guest SDK state, so no closure.
    { "account.query", NX_SDK_L0, 0u, NULL },
    // nn::image JpegDecoder (src/sdk/image_jpeg.c): L2 on the decoder object; only Decode has a row, the setters,
    // Analyze and the getters stay lifted on the same guest bytes (partial-ok)
    { "image.jpegdec", NX_SDK_L2, NX_SDK_F_PARTIAL_OK, "11JpegDecoder" },
};
const NxSdkFamily *syshost_sdk_families(uint32_t *count) {
    if (count) *count = sizeof g_families / sizeof g_families[0];
    return g_families;
}

static SyshostSync g_sync_default;   // (inst NULL: rows whose env has no instance)
int syshost_set_sync(SyshostInstance *inst, const SyshostSync *sync) {
    SyshostSync *d = inst ? &inst->sync : &g_sync_default;
    if (!sync) { memset(d, 0, sizeof *d); return SYSHOST_OK; }
    if (sync->size < sizeof(uint32_t) + sizeof(void *)) return SYSHOST_E_INVALID;
    SyshostSync t;
    memset(&t, 0, sizeof t);
    memcpy(&t, sync, sync->size < sizeof t ? sync->size : sizeof t);
    t.size = sizeof t;
    *d = t;
    return SYSHOST_OK;
}
const SyshostSync *syshost__sdk_sync(const NxSdkEnv *env) {
    const SyshostInstance *inst = env ? (const SyshostInstance *)env->lib : NULL;
    return inst && inst->sync.size ? &inst->sync : &g_sync_default;
}
void syshost__sdk_fatal(const NxSdkEnv *env, const char *msg) {
    const SyshostInstance *inst = env ? (const SyshostInstance *)env->lib : NULL;
    if (inst && inst->host.fatal) inst->host.fatal(inst->host.ctx, msg);
    fprintf(stderr, "[hos] fatal: %s\n", msg);
    abort();
}
