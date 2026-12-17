// src/front/prepo.c: prepo (play reports). SPDX-License-Identifier: MIT
//
// A game sends play reports (usage statistics) to prepo:u (prepo:a / prepo:a2 on older SDKs). There is no report server
// for a port, so every report is accepted and dropped: result 0 and nothing kept. The three queries answer as an idle
// console with nothing queued: GetTransmissionStatus 0, GetSystemSessionId 0, IsUserAgreementCheckEnabled false. Any other
// command answers result 0 and writes nothing. Names and command ids follow the public Switchbrew service list.
#include <string.h>
#include "internal.h"

int syshost__prepo_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp) {
    (void)o;
    resp->result = 0;
    uint32_t n = 0;
    switch (req->cmd) {
    case 10300: n = 4; break;   // GetTransmissionStatus: u32 0 (nothing waiting)
    case 10400: n = 8; break;   // GetSystemSessionId: u64 0
    case 40100: n = 1; break;   // IsUserAgreementCheckEnabled: false
    default: break;             // SaveReport* (101xx), SaveSystemReport* (201xx), RequestImmediateTransmission, ...: dropped
    }
    if (n) memset(resp->data, 0, n), resp->data_size = n;
    syshost__log(inst, SYSHOST_LOG_DEBUG, "[prepo] cmd %u (dropped)", req->cmd);
    return SYSHOST_OK;
}
