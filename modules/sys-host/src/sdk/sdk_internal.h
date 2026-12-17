// src/sdk: the SDK API rows (CONTRACTS 4.9). Internal declarations. SPDX-License-Identifier: MIT
#pragma once
#include "syshost_sdk.h"

// Each src/sdk/<ns>.c defines its rows as a static array and an accessor listed in table.c.
const NxSdkRow *syshost__sdk_util_rows(uint32_t *count);
const NxSdkRow *syshost__sdk_os_rows(uint32_t *count);
const NxSdkRow *syshost__sdk_zlib_rows(uint32_t *count);
const NxSdkRow *syshost__sdk_account_rows(uint32_t *count);
const NxSdkRow *syshost__sdk_image_rows(uint32_t *count);

// src/front/account.c: the one local user's nickname (the profile every port's acc:u0 service answers).
const char *syshost__account_nickname(void);

// table.c: the guest thread services of the nn::os rows (the env's instance, else the process default), and the
// SDK's abort (the instance's fatal; never returns).
const SyshostSync *syshost__sdk_sync(const NxSdkEnv *env);
void syshost__sdk_fatal(const NxSdkEnv *env, const char *msg) __attribute__((noreturn));

// Guest memory through the env (NULL = not mapped).
static inline void *sdk_g2h(const NxSdkEnv *e, uint64_t a, uint64_t n, int write) {
    return (e && e->g2h && a) ? e->g2h(e->ctx, a, n, write) : (void *)0;
}
static inline void sdk_os_write(const NxSdkEnv *e, uint64_t a, uint64_t n) {
    if (e && e->os_write) e->os_write(e->ctx, a, n);
}
