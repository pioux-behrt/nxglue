// compat/ipc.h: the old IPC names over core/rt, so port services/*.c compile unchanged (outside the ABI; layer
// rt-binders). The structs are the library's (same field names); SERVICE() is NXRT_SERVICE().
// SPDX-License-Identifier: MIT
#pragma once
#include "kernel.h"

typedef NxrtIpcBuf IpcBuf;
typedef NxrtIpcReq IpcReq;
typedef NxrtIpcResp IpcResp;
typedef NxrtService Service;
typedef NxrtServiceFn ServiceHandler;
typedef NxrtServiceDef ServiceDef;

#define IN(type, off) (*(const type *)(req->data + (off)))
#define OUT(type, off) (*(type *)(resp->data + (off)))
static inline void resp_size(IpcResp *resp, uint32_t n) { nxrt_resp_size(resp, n); }
static inline IpcBuf *out_buf(IpcReq *req, int i) { return nxrt_ipc_out_buf(req, i); }
static inline IpcBuf *in_buf(IpcReq *req, int i) { return nxrt_ipc_in_buf(req, i); }
static inline Service *service_new(const char *name, ServiceHandler h, void *state) { return nxrt_service_new(name, h, state); }
static inline Service *service_lookup(const char *name) { return nxrt_service_lookup(name); }
static inline void ipc_return_object(IpcResp *resp, Service *s) { nxrt_ipc_return_object(resp, s); }
#define SERVICE(sname, fn) NXRT_SERVICE(sname, fn)
