// src/front/svc_acc.c: acc:u0, one local user (syshost_account_local_user; CONTRACTS 4.17). SPDX-License-Identifier: MIT
// IAccountServiceForApplication: the user count / list / last opened user, IProfile (ProfileBase: uid, u64 timestamp,
// nickname[0x21]), IManagerForApplication. Layouts after Switchbrew's Account services page.
#include "svc.h"
#include <stdio.h>
#include "syshost_account.h"

// The nickname: the menu row user_name (System page "Player name", saved in the player's ini; NXGLUE_USER_NAME env
// locks it, profile [hos] user_name is the port default; default Player, owner 12-06), read at each call so a menu
// change reaches the next Get. Logged once per new value.
static void nickname(SyshostInstance *inst, char *out, size_t cap) {
    char t[SYSHOST_MENU_TEXT_SIZE];
    uint32_t o = 0;
    if (syshost_menu_get(inst, "user_name", NULL, t, sizeof t, &o) != SYSHOST_OK || !t[0]) snprintf(t, sizeof t, "Player");
    snprintf(out, cap, "%s", t);
    pthread_mutex_lock(&inst->menu.lock);
    int fresh = strcmp(inst->menu.user_name_logged, out) != 0;
    if (fresh) snprintf(inst->menu.user_name_logged, sizeof inst->menu.user_name_logged, "%s", out);
    pthread_mutex_unlock(&inst->menu.lock);
    static const char *const from[] = {"default", "port profile", "ini", "menu", "env"};
    if (fresh) syshost__log(inst, SYSHOST_LOG_INFO, "[syshost] acc GetNickname = \"%s\" (%s)", out, o < 5 ? from[o] : "?");
}

static void fill_uid_list(SyshostInstance *inst, const SyshostReq *req, int with_user) {
    const SyshostBuf *b = hh_out_buf(req, 0);
    uint8_t *p = (uint8_t *)hh_buf(inst, b, 1);
    if (!p) return;
    memset(p, 0, b->size);
    if (with_user && b->size >= 16) syshost_account_local_user(p);
}

static void profile(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    switch (req->cmd) {
    case 0: case 1: {   // Get (+ UserData in B) / GetBase -> ProfileBase 0x38
        uint8_t uid[16];
        syshost_account_local_user(uid);
        hh_size(resp, 0x38);
        memcpy(resp->data, uid, 16);
        uint64_t ts = 1600000000;
        memcpy(resp->data + 16, &ts, 8);
        char nm[SYSHOST_USER_NAME_MAX + 1];   // nickname[0x20]: at most 31 bytes + NUL
        nickname(inst, nm, sizeof nm);
        size_t n = strlen(nm);
        memcpy(resp->data + 24, nm, n > 31 ? 31 : n);
        if (req->cmd == 0) {
            const SyshostBuf *b = hh_out_buf(req, 0);
            uint8_t *p = (uint8_t *)hh_buf(inst, b, 1);
            if (p) memset(p, 0, b->size);
        }
        break;
    }
    case 10: case 11: hh_out32(resp, 0, 0); break;   // GetImageSize, LoadImage: no picture
    default: hh_ok_log(inst, "IProfile", req, resp);
    }
}
static const HhIface k_profile = {"IProfile", profile, NULL};

static void manager(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    switch (req->cmd) {
    case 0: break;                                            // CheckAvailability
    case 1: hh_out64(resp, 0, 0x1234567890abcdefull); break;  // GetAccountId
    default: hh_ok_log(inst, "IManagerForApplication", req, resp);
    }
}
static const HhIface k_manager = {"IManagerForApplication", manager, NULL};

static void acc_u0(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    uint8_t uid[16];
    syshost_account_local_user(uid);
    switch (req->cmd) {
    case 0: hh_out32(resp, 0, 1); break;                                             // GetUserCount
    case 1: hh_out8(resp, 0, req->data_size >= 16 && !memcmp(req->data, uid, 16)); break;   // GetUserExistence
    case 2: case 3: case 141: fill_uid_list(inst, req, 1); break;   // ListAllUsers / ListOpenUsers / ListQualifiedUsers
    case 4: case 51: hh_out(resp, 0, uid, 16); break;               // GetLastOpenedUser / TrySelectUserWithoutInteraction
    case 5: hh_return(inst, resp, &k_profile, NULL); break;         // GetProfile
    case 50: hh_out8(resp, 0, 0); break;                            // IsUserRegistrationRequestPermitted
    case 100: case 140: case 160: break;                            // InitializeApplicationInfo (V0 / V1 / V2)
    case 101: hh_return(inst, resp, &k_manager, NULL); break;       // GetBaasAccountManagerForApplication
    // ListOpenContextStoredUsers: a fresh launch pushed no open users, so the list is empty; the buffer must still be
    // written (the SDK counts the non-zero uids of an uninitialised stack buffer)
    case 131: fill_uid_list(inst, req, 0); break;
    case 150: hh_out8(resp, 0, 0); break;                           // IsUserAccountSwitchLocked
    default: hh_ok_log(inst, "acc:u0", req, resp);
    }
}
const HhIface hh_acc_u0 = {"acc:u0", acc_u0, NULL};
