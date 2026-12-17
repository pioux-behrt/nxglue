// src/front/svc_misc.c: pctl, aoc:u, caps:u / caps:su, nim:eca, btm:u (CONTRACTS 4.17). SPDX-License-Identifier: MIT
// Parental controls off; no add-on content (its base id is the profile's title id + 0x1000); the album and the eShop
// client answer success and do nothing. Bluetooth LE (btm:u) is off: its events exist and are never signalled. Command ids after Switchbrew's pages.
#include "svc.h"

static void pctl_service(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    switch (req->cmd) {
    case 1018: case 1031: case 1035: hh_out8(resp, 0, 0); break;   // restrictions off
    case 1032: hh_out32(resp, 0, 0); break;                        // GetSafetyLevel
    default: hh_ok_log(inst, "IParentalControlService", req, resp);
    }
}
static const HhIface k_pctl_service = {"IParentalControlService", pctl_service, NULL};
static void pctl(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    if (req->cmd == 0 || req->cmd == 1) hh_return(inst, resp, &k_pctl_service, NULL);   // CreateService(WithoutInitialize)
    else hh_ok_log(inst, "pctl", req, resp);
}
const HhIface hh_pctl = {"pctl", pctl, NULL};

static void aoc_u(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    switch (req->cmd) {
    case 2: case 3: hh_out32(resp, 0, 0); break;                             // CountAddOnContent / ListAddOnContent
    case 5: hh_out64(resp, 0, inst->svc->cfg.title_id + 0x1000); break;     // GetAddOnContentBaseId
    case 8: hh_copy_handle(resp, hh_event(inst)); break;                     // GetAddOnContentListChangedEvent
    default: hh_ok_log(inst, "aoc:u", req, resp);
    }
}
const HhIface hh_aoc_u = {"aoc:u", aoc_u, NULL};

static void caps(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    hh_ok_log(inst, "caps", req, resp);
}
const HhIface hh_caps = {"caps", caps, NULL};

static const HhIface k_shop = {"IShopServiceAccessServer", caps, NULL};
static void nim_eca(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    if (req->cmd == 0) hh_return(inst, resp, &k_shop, NULL);   // CreateServerInterface
    else hh_ok_log(inst, "nim:eca", req, resp);
}
const HhIface hh_nim_eca = {"nim:eca", nim_eca, NULL};

// btm:u: GetCore (0) gives IBtmUserCore. Its Acquire*Event commands answer "acquired" with a fresh event that is never
// signalled (no BLE device ever appears); everything else answers success.
static void btm_user_core(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    switch (req->cmd) {
    case 0: case 17: case 26: case 33:   // AcquireBleScanEvent / BleConnectionEvent / BleServiceDiscoveryEvent / BleMtuConfigEvent
        hh_out8(resp, 0, 1);
        hh_copy_handle(resp, hh_event(inst));
        break;
    default: hh_ok_log(inst, "IBtmUserCore", req, resp);
    }
}
static const HhIface k_btm_user_core = {"IBtmUserCore", btm_user_core, NULL};
static void btm_u(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    if (req->cmd == 0) hh_return(inst, resp, &k_btm_user_core, NULL);   // GetCore
    else hh_ok_log(inst, "btm:u", req, resp);
}
const HhIface hh_btm_u = {"btm:u", btm_u, NULL};
