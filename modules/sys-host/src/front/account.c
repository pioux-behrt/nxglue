// src/front/account.c: the account applets' answers (include/syshost_account.h). SPDX-License-Identifier: MIT
//
// Ports answered nn::account with their own copies of the same local user; a title whose start screen waits on the
// user-selector applet (StartPselApplet) never answers without a hook for ShowUserSelector / ShowUserCreator. This is that answer, once.
#include <string.h>
#include "syshost_account.h"
#include "../sdk/sdk_internal.h"

static const uint8_t local_user[16] = {0x4c, 0x41, 0x52, 0x65, 0x63, 0x6f, 0x6d, 0x70, 0x01, 0, 0, 0, 0, 0, 0, 0x01};

// The local user's nickname: the ports' acc:u0 profile ("Link", the LAS Recomp lineage) and the account.query rows.
const char *syshost__account_nickname(void) { return "Link"; }

void syshost_account_local_user(uint8_t uid[16]) {
    if (uid) memcpy(uid, local_user, sizeof local_user);
}

uint32_t syshost_account_applet(uint32_t which, uint8_t *uid, void (*log)(void *user, const char *line), void *user) {
    switch (which) {
    case SYSHOST_ACCOUNT_USER_SELECTOR:
        if (uid) memcpy(uid, local_user, sizeof local_user);
        if (log) log(user, "[account] user selector: the local user");
        return 0;
    case SYSHOST_ACCOUNT_USER_CREATOR:
        if (log) log(user, "[account] user creator: skipped (the local user exists)");
        return 0;
    default:
        if (log) log(user, "[account] unknown account applet: not answered");
        return SYSHOST_ACCOUNT_E_UNKNOWN;
    }
}
