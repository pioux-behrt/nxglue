// TIPC (SDK 12+: sm: and a few system services). The command is the message type - 16; the raw data follows the
// descriptors with no padding and no SFCI header; the response is the message type, the handles, then the result
// and the data. (Format as in the ports' ipc.c; its MIT reference is listed in
// core/rt/THIRD_PARTY.md.)
// SPDX-License-Identifier: MIT
#include "ipc_internal.h"

uint32_t nxrt_ipc_tipc(Session *sess, uint32_t *msg, uint32_t cap_words, NxrtIpcReq *req, uint32_t *raw, uint32_t raw_words) {
    NxrtIpcResp resp;
    memset(&resp, 0, sizeof resp);
    resp.size = sizeof resp;
    NxrtService *svc = __atomic_load_n(&sess->svc, __ATOMIC_ACQUIRE);
    if (!svc) { LOG("[ipc] TIPC request on a closed session\n"); return NXRT_R_INVALID_HANDLE; }
    req->cmd = req->type - 16;
    req->data = (const uint8_t *)raw;
    req->data_size = raw_words * 4;
    svc->handler(svc, req, &resp);
    if (!nxrt_ipc_objects_to_handles(&resp, svc->name)) return NXRT_R_OUT_OF_RESOURCE;
    uint32_t type = req->type;
    int has_handles = resp.ncopy || resp.nmove;
    uint32_t hw = has_handles ? 1u + (uint32_t)(resp.ncopy + resp.nmove) : 0;
    if (resp.data_size > NXRT_IPC_MAX_DATA) resp.data_size = NXRT_IPC_MAX_DATA;
    uint32_t dw = (resp.data_size + 3) / 4;
    if (2 + hw + 1 + dw > cap_words) {
        COUNT(n_ipc_limit);
        dw = cap_words - 3 - hw;
        LOG("[ipc] %s cmd %u: TIPC response too large, data cut to %u bytes\n", svc->name, req->cmd, dw * 4);
        resp.data_size = dw * 4;
    }
    memset(msg, 0, (cap_words < 0x40 ? cap_words : 0x40) * 4);   // (the first 0x100 bytes, as before)
    uint32_t *q = msg + 2;
    if (has_handles) {
        *q++ = ((uint32_t)resp.ncopy << 1) | ((uint32_t)resp.nmove << 5);
        for (int i = 0; i < resp.ncopy; i++) *q++ = resp.copy_handles[i];
        for (int i = 0; i < resp.nmove; i++) *q++ = resp.move_handles[i];
    }
    q[0] = resp.result;
    memcpy(q + 1, resp.data, resp.data_size);
    msg[0] = type;
    msg[1] = (1 + (resp.data_size + 3) / 4) | (has_handles ? 0x80000000u : 0);
    return NXRT_R_OK;
}
