// tools/rec/hhrec_tap.h: the recorder tap inside libsyshost (built only with -DSYSHOST_REC_TAP). SPDX-License-Identifier: MIT
// Records, for a port that links this library, the IPC of the services named in NXGLUE_DEBUG_TRACE=rec_services and every piece of
// guest memory those services read while handling a request (hhrec kind 5), so `hhreplay golden --pcm` can render the
// session again, deterministically, on any build. Scratch builds only: make SYSHOST_REC_TAP=1 (see README "Recording").
#ifndef HHREC_TAP_H
#define HHREC_TAP_H
#include "syshost.h"
void syshost__tap_create(SyshostHost *host);     // wraps host->g2h (the port's own ctx is kept)
void syshost__tap_open(uint32_t id, const char *name);
int syshost__tap_request(SyshostInstance *inst, uint32_t object, const SyshostReq *req, SyshostResp *resp,
                         int (*real)(SyshostInstance *, uint32_t, const SyshostReq *, SyshostResp *));
#endif
