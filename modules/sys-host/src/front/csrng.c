// src/front/csrng.c: csrng, the random number service (spl: GenerateRandomBytes). SPDX-License-Identifier: MIT
//
// Command 0 GenerateRandomBytes fills the output buffer (the first non-empty B or C buffer) with bytes from the host's
// CSPRNG (syshost__plat_random: getrandom, BCryptGenRandom, arc4random_buf). The old port stubs answered success and left the
// buffer as it was, so a game seeding from csrng read uninitialised memory. Any other command answers success and
// writes nothing. Names and shapes follow the public Switchbrew service list.
#include <string.h>
#include "internal.h"

int syshost__csrng_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp) {
    (void)o;
    resp->result = 0;
    if (req->cmd != 0) {
        syshost__log(inst, SYSHOST_LOG_DEBUG, "[csrng] cmd %u (ok)", req->cmd);
        return SYSHOST_OK;
    }
    const SyshostBuf *out = NULL;
    if (req->nb && req->b[0].size) out = &req->b[0];
    else if (req->nc && req->c[0].size) out = &req->c[0];
    if (!out) return SYSHOST_OK;            // (an empty request: nothing to fill)
    uint8_t *p = (uint8_t *)inst->host.g2h(inst->host.ctx, out->addr, out->size, 1);
    if (!p) { resp->result = 0x66f; return SYSHOST_OK; }   // (module 111, as hwopus: a buffer the host cannot map)
    if (inst->host.os_write) inst->host.os_write(inst->host.ctx, out->addr, out->size);
    if (!syshost__plat_random(p, (size_t)out->size)) {
        syshost__log(inst, SYSHOST_LOG_ERROR, "[csrng] the host random source failed");
        resp->result = 0x66f;
    }
    return SYSHOST_OK;
}
