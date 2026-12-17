// src/sdk/account.c: nn::account query rows (family "account.query", design S8 first cut). SPDX-License-Identifier: MIT
//
// The answers of the one local user (src/front/account.c: the same uid and nickname every port's acc:u0 service has
// answered since the LAS Recomp lineage), so the API front and the service front give the same results (design 3.4:
// one backend, two fronts). Behaviour observed on the user's own executable (the retail functions over
// IAccountServiceForApplication) and pinned by tests/unit/t_sdk_account.c; mode F (tools/sdkbind SDKDIFF) compares
// each row with the lifted function talking to the port's service front.
//
// Tier L0 in the binding sense: no guest-visible SDK state is read or written (the session the lifted Initialize opens
// stays lifted and untouched), so no family closure is needed. Left lifted: Initialize* (opens the session), the
// UserHandle family (OpenUser / OpenPreselectedUser / TryOpenPreselectedUser / CloseUser / GetUserId and the
// network-service-account calls: a handle holds an nn::sf object pointer and the SDK's 8-slot open-user table; nn::ec
// takes the handle too), ListOpenUsers / Push / PopOpenUsers (the SDK's open-user table), LoadProfileImage /
// GetProfileImageSize, the applets (syshost_account.h: port HLE hooks).
#include <string.h>
#include "syshost_account.h"
#include "sdk_internal.h"

#define ACC_USERS_MAX 8   // the SDK's list buffer: ListAllUsers asks the service for 8 uids

static int put(const NxSdkEnv *env, uint64_t a, const void *src, uint64_t n) {
    uint8_t *p = sdk_g2h(env, a, n, 1);
    if (!p) return 0;
    memcpy(p, src, n);
    sdk_os_write(env, a, n);
    return 1;
}

// nn::account::GetUserCount(int *count): 1 (the local user). nn::Result 0.
static int32_t acc_user_count(const NxSdkEnv *env, uint64_t count) {
    int32_t c = 1;
    put(env, count, &c, 4);
    return 0;
}

// nn::account::ListAllUsers / ListQualifiedUsers(int *count, Uid *out, int n): the SDK reads 8 uids from the service,
// counts the leading non-zero ones (1 here), then writes ALL n entries of out (the users first, the rest zero uids)
// when n >= 1, and *count = the user count whatever n is (not cut to n).
static int32_t acc_list_users(const NxSdkEnv *env, uint64_t count, uint64_t out, int32_t n) {
    uint8_t uid[16], zero[16] = {0};
    syshost_account_local_user(uid);
    int32_t users = 1;
    for (int32_t i = 0; i < n; i++) put(env, out + (uint64_t)i * 16, i < users ? uid : zero, 16);
    put(env, count, &users, 4);
    return 0;
}

// nn::account::GetUserExistence(bool *out, Uid const &uid): true for the local user only.
static int32_t acc_user_existence(const NxSdkEnv *env, uint64_t out, uint64_t puid) {
    uint8_t uid[16];
    syshost_account_local_user(uid);
    const uint8_t *q = sdk_g2h(env, puid, 16, 0);
    uint8_t b = q && !memcmp(q, uid, 16);
    put(env, out, &b, 1);
    return 0;
}

// nn::account::GetLastOpenedUser(Uid *out): the local user.
static int32_t acc_last_opened(const NxSdkEnv *env, uint64_t out) {
    uint8_t uid[16];
    syshost_account_local_user(uid);
    put(env, out, uid, 16);
    return 0;
}

// nn::account::GetNickname(Nickname *out, Uid const &uid): the 32 name bytes of the profile, then out[32] = 0
// (Nickname = 33 bytes, zero padded). The service front answers the one profile for any uid, so the row does too.
static int32_t acc_nickname(const NxSdkEnv *env, uint64_t out, uint64_t puid) {
    (void)puid;
    uint8_t nick[33];
    memset(nick, 0, sizeof nick);
    const char *s = syshost__account_nickname();
    memcpy(nick, s, strnlen(s, 32));
    put(env, out, nick, sizeof nick);
    return 0;
}

static const NxSdkRow g_rows[] = {
    SYSHOST_SDK_FN("account.query", NX_SDK_L0, "_ZN2nn7account12GetUserCountEPi", "p>i", acc_user_count),
    SYSHOST_SDK_FN("account.query", NX_SDK_L0, "_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi", "ppi>i", acc_list_users),
    SYSHOST_SDK_FN("account.query", NX_SDK_L0, "_ZN2nn7account18ListQualifiedUsersEPiPNS0_3UidEi", "ppi>i", acc_list_users),
    SYSHOST_SDK_FN("account.query", NX_SDK_L0, "_ZN2nn7account16GetUserExistenceEPbRKNS0_3UidE", "pp>i", acc_user_existence),
    SYSHOST_SDK_FN("account.query", NX_SDK_L0, "_ZN2nn7account17GetLastOpenedUserEPNS0_3UidE", "p>i", acc_last_opened),
    SYSHOST_SDK_FN("account.query", NX_SDK_L0, "_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE", "pp>i", acc_nickname),
};
const NxSdkRow *syshost__sdk_account_rows(uint32_t *count) {
    *count = sizeof g_rows / sizeof g_rows[0];
    return g_rows;
}
