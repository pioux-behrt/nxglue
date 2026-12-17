// sm: the service manager, the one port a guest connects to by name (CMIF, and TIPC on SDK 12+: the same commands).
// SPDX-License-Identifier: MIT
#include "ipc_internal.h"

static void sm_handler(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0:   // RegisterClient
        break;
    case 1: {   // GetServiceHandle(name)
        char name[9] = {0};
        if (req->data_size >= 8) memcpy(name, req->data, 8);
        LOG("[sm] GetService %s\n", name);
        nxrt_ipc_return_object(resp, nxrt_service_lookup(name));
        break;
    }
    default:
        LOG("[sm] unknown cmd %u\n", req->cmd);
    }
}
const NxrtServiceDef nxrt_ipc_sm_def = {"sm:", sm_handler};
