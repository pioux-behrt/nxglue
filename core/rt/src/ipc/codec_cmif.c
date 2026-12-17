// The HIPC message codec and the CMIF layer: request, control (domain conversion, clone, pointer buffer size),
// close, domain messages; TIPC goes to codec_tipc.c. One reader, one writer, every count checked against the
// limits of nxglue_rt.h (CONTRACTS 7). The bytes written are those of every port's ipc.c.
// SPDX-License-Identifier: MIT
#include "ipc_internal.h"

static uint64_t buf_addr(const uint32_t *w) {
    return w[1] | ((uint64_t)(w[2] >> 28) << 32) | ((uint64_t)((w[2] >> 2) & 7) << 36);
}

static uint32_t limit(const char *what, unsigned n, const char *who) {
    COUNT(n_ipc_limit);
    LOG("[ipc] %s: %u %s (more than the limit): request refused\n", who, n, what);
    return NXRT_R_OUT_OF_RESOURCE;
}
// The descriptors run past the message buffer (review F12, 11-21): refused like a count over the limit, before a read.
static uint32_t past_end(const char *what, const char *who) {
    COUNT(n_ipc_limit);
    LOG("[ipc] %s: %s past the message buffer: request refused\n", who, what);
    return NXRT_R_OUT_OF_RESOURCE;
}

// New objects of a non-domain response: one session each, as move handles after the handler's own.
bool nxrt_ipc_objects_to_handles(NxrtIpcResp *resp, const char *who) {
    if (resp->ncopy > NXRT_IPC_MAX_HANDLES || resp->nmove < 0 || resp->nmove + resp->nobjects > NXRT_IPC_MAX_HANDLES) {
        limit("handles in the response", (unsigned)(resp->ncopy + resp->nmove + resp->nobjects), who);
        return false;
    }
    for (int i = 0; i < resp->nobjects; i++) resp->move_handles[resp->nmove++] = nxrt_session_new(resp->objects[i]);
    resp->nobjects = 0;
    return true;
}

static uint32_t handle(Session *sess, uint32_t *msg, uint32_t cap_words, uint32_t h) {
    const char *who = sess->named ? sess->named->name : "?";
    NxrtIpcReq req;
    NxrtIpcResp resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    req.size = sizeof req;
    resp.size = sizeof resp;
    uint32_t *end = msg + cap_words;
    req.type = msg[0] & 0xFFFF;
    int nx = (msg[0] >> 16) & 0xF, na = (msg[0] >> 20) & 0xF, nb = (msg[0] >> 24) & 0xF;
    uint32_t raw_words = msg[1] & 0x3FF;
    uint32_t cflags = (msg[1] >> 10) & 0xF;
    if (nx > NXRT_IPC_MAX_BUFS || na > NXRT_IPC_MAX_BUFS || nb > NXRT_IPC_MAX_BUFS) return limit("buffer descriptors", (unsigned)(nx + na + nb), who);
    uint32_t *p = msg + 2;
    if (msg[1] & 0x80000000u) {
        if (p >= end) return past_end("the handle descriptor", who);
        uint32_t hd = *p++;
        req.ncopy = (hd >> 1) & 0xF;
        req.nmove = (hd >> 5) & 0xF;
        if (req.ncopy > NXRT_IPC_MAX_HANDLES || req.nmove > NXRT_IPC_MAX_HANDLES) return limit("handles", (unsigned)(req.ncopy + req.nmove), who);
        if (end - p < (ptrdiff_t)((hd & 1) * 2 + req.ncopy + req.nmove)) return past_end("the pid and handles", who);
        if (hd & 1) { req.pid = p[0] | ((uint64_t)p[1] << 32); p += 2; }
        for (int i = 0; i < req.ncopy; i++) req.copy_handles[i] = *p++;
        for (int i = 0; i < req.nmove; i++) req.move_handles[i] = *p++;
    }
    if (end - p < (ptrdiff_t)(2 * nx + 3 * na + 3 * nb)) return past_end("the buffer descriptors", who);
    for (int i = 0; i < nx; i++, p += 2) {
        req.x[i].addr = p[1] | ((uint64_t)((p[0] >> 12) & 0xF) << 32) | ((uint64_t)((p[0] >> 6) & 0x7) << 36);
        req.x[i].size = p[0] >> 16;
    }
    req.nx = nx;
    for (int i = 0; i < na; i++, p += 3) {
        req.a[i].size = p[0] | ((uint64_t)((p[2] >> 24) & 0xF) << 32);
        req.a[i].addr = buf_addr(p);
    }
    req.na = na;
    for (int i = 0; i < nb; i++, p += 3) {
        req.b[i].size = p[0] | ((uint64_t)((p[2] >> 24) & 0xF) << 32);
        req.b[i].addr = buf_addr(p);
    }
    req.nb = nb;
    uint32_t *raw = p;
    if (raw + raw_words > end) {   // (the payload runs past the message buffer: read only what is there)
        COUNT(n_ipc_limit);
        LOG("[ipc] %s: %u raw words past the message buffer, cut to %u\n", who, raw_words, (unsigned)(end - raw));
        raw_words = (uint32_t)(end - raw);
    }
    // raw data is aligned to 16 bytes relative to the message start
    uint32_t *aligned = (uint32_t *)(((uintptr_t)raw + 15) & ~(uintptr_t)15);
    if (cflags >= 2) {
        uint32_t *cdesc = raw + raw_words;
        int ncd = cflags == 2 ? 1 : (int)cflags - 2;
        if (ncd > NXRT_IPC_MAX_BUFS || cdesc + 2 * ncd > end) return limit("receive-list entries", (unsigned)ncd, who);
        for (int i = 0; i < ncd; i++) {
            req.c[i].addr = cdesc[2 * i] | ((uint64_t)(cdesc[2 * i + 1] & 0xFFFF) << 32);
            req.c[i].size = cdesc[2 * i + 1] >> 16;
        }
        req.nc = ncd;
    }

    if (req.type == 2 || req.type == 15) {   // close (CMIF / TIPC)
        LOG("[ipc] close session %s (handle %x)\n", who, h);
        if (!__atomic_load_n(&sess->domain, __ATOMIC_ACQUIRE)) {   // (a domain's objects stay: closed one by one)
            NxrtService *s = __atomic_exchange_n(&sess->svc, NULL, __ATOMIC_SEQ_CST);
            if (s) nxrt_service_release(s);
        }
        return NXRT_R_OK;
    }
    if (req.type >= 16) return nxrt_ipc_tipc(sess, msg, cap_words, &req, raw, raw_words);

    NxrtService *svc = __atomic_load_n(&sess->svc, __ATOMIC_ACQUIRE);
    Domain *domain = __atomic_load_n(&sess->domain, __ATOMIC_ACQUIRE);
    if (!svc && !domain) { LOG("[ipc] request on the closed session %s (handle %x)\n", who, h); return NXRT_R_INVALID_HANDLE; }
    uint8_t *payload = (uint8_t *)aligned;
    bool dom = false;   // the response is domain-wrapped
    NxrtService *target = NULL;   // (a reference held while its handler runs)
    if (req.type == 4 || req.type == 6) {
        if (domain) {
            dom = true;
            uint8_t dcmd = payload[0];
            uint8_t nin = payload[1];
            uint16_t dsize = *(uint16_t *)(payload + 2);
            req.domain_obj = *(uint32_t *)(payload + 4);
            if (dcmd == 2) {   // close object
                nxrt_domain_close(domain, req.domain_obj);
                goto write_response;
            }
            if (nin > NXRT_IPC_MAX_OBJECTS) return limit("domain input objects", nin, who);
            req.ndomain_in = nin;
            for (int i = 0; i < nin; i++) req.domain_in_objs[i] = *(uint32_t *)(payload + 16 + dsize + 4 * i);
            payload += 16;
        }
        if (memcmp(payload, "SFCI", 4)) {
            char b[24 * 9 + 1];
            for (int i = 0; i < 24 && msg + i < end; i++) snprintf(b + 9 * i, 10, " %08x", msg[i]);
            LOG("[ipc] bad SFCI magic on %s (domain=%d):%s\n", who, domain != NULL, b);
        }
        req.cmd = *(uint32_t *)(payload + 8);
        req.data = payload + 16;
        req.data_size = raw_words * 4 > 32 ? raw_words * 4 - 32 : 0;
        if (domain) {
            target = nxrt_domain_get(domain, req.domain_obj);
            if (!target) { LOG("[ipc] domain object %u missing\n", req.domain_obj); return NXRT_R_INVALID_HANDLE; }
        } else {
            target = svc;
            nxrt_service_ref(target);
        }
        target->handler(target, &req, &resp);
    } else if (req.type == 5 || req.type == 7) {   // control
        req.cmd = *(uint32_t *)(payload + 8);
        LOG("[ipc] control %u on %s (handle %x)\n", req.cmd, who, h);
        switch (req.cmd) {
        case 0:   // ConvertCurrentObjectToDomain
            if (!domain && svc) {
                Domain *d = nxrt_domain_new(svc);
                nxrt_domain_ref(d);   // (this session's)
                Domain *none = NULL;
                if (!__atomic_compare_exchange_n(&sess->domain, &none, d, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
                    klock();
                    nxrt_domain_unref_locked(d);   // (another thread converted it first)
                    kunlock();
                    nxrt_ipc_drain();
                }
            }
            nxrt_resp_size(&resp, 4);
            *(uint32_t *)resp.data = 1;
            break;
        case 2: case 4: {   // CloneCurrentObject(Ex)
            uint32_t c = nxrt_session_new_shared(svc ? svc : sess->named, domain);
            if (c) resp.move_handles[resp.nmove++] = c;
            break;
        }
        case 3:   // QueryPointerBufferSize
            *(uint16_t *)resp.data = 0x8000;
            nxrt_resp_size(&resp, 4);
            break;
        default:
            LOG("[ipc] control cmd %u\n", req.cmd);
        }
    } else {
        LOG("[ipc] message type %u\n", req.type);
    }

write_response:;
    const char *tname = target ? target->name : who;
    // returned objects: domain objects or new sessions
    uint32_t domain_out[NXRT_IPC_MAX_OBJECTS];
    int ndomain_out = 0;
    uint32_t rc = NXRT_R_OK;
    if (dom) {
        if (resp.nobjects > NXRT_IPC_MAX_OBJECTS) resp.nobjects = NXRT_IPC_MAX_OBJECTS;
        for (int i = 0; i < resp.nobjects; i++) {
            int id = nxrt_domain_add(domain, resp.objects[i]);
            if (!id) {   // (full: ids 1..255 are taken)
                COUNT(n_ipc_limit);
                LOG("[ipc] domain of %s full (%d objects): %s not added\n", who, NXRT_IPC_DOMAIN_SLOTS - 1, resp.objects[i]->name);
                resp.result = NXRT_R_OUT_OF_RESOURCE;
                continue;
            }
            domain_out[ndomain_out++] = (uint32_t)id;
        }
    } else if (!nxrt_ipc_objects_to_handles(&resp, tname)) rc = NXRT_R_OUT_OF_RESOURCE;
    if (target) nxrt_service_release(target);
    if (rc) return rc;
    if (resp.ncopy > NXRT_IPC_MAX_HANDLES || resp.nmove > NXRT_IPC_MAX_HANDLES || resp.ncopy < 0 || resp.nmove < 0)
        return limit("handles in the response", (unsigned)(resp.ncopy + resp.nmove), tname);
    int has_handles = resp.ncopy || resp.nmove;
    if (resp.data_size > NXRT_IPC_MAX_DATA) resp.data_size = NXRT_IPC_MAX_DATA;
    // fit the buffer: header 2, handle words, up to 3 words of padding, domain 4 + ids, SFCO 4, data
    uint32_t fixed = 2 + (has_handles ? 1u + (uint32_t)(resp.ncopy + resp.nmove) : 0) + 3 + 4 + (dom ? 4u + (uint32_t)ndomain_out : 0);
    if (fixed + (resp.data_size + 3) / 4 > cap_words) {
        COUNT(n_ipc_limit);
        uint32_t dw = cap_words > fixed ? cap_words - fixed : 0;
        LOG("[ipc] %s cmd %u: response of %u bytes cut to %u (message buffer)\n", tname, req.cmd, resp.data_size, dw * 4);
        resp.data_size = dw * 4;
    }
    memset(msg, 0, (cap_words < 0x40 ? cap_words : 0x40) * 4);   // (the first 0x100 bytes, as before)
    uint32_t *w = msg;
    uint32_t payload_words = 4 + (resp.data_size + 3) / 4;   // SFCO header + data
    if (dom) payload_words += 4 + (uint32_t)ndomain_out;
    uint32_t raw_size = payload_words + 4;   // + alignment padding
    w[0] = 0;   // type 0 response
    w[1] = raw_size | (has_handles ? 0x80000000u : 0);
    uint32_t *q = w + 2;
    if (has_handles) {
        *q++ = ((uint32_t)resp.ncopy << 1) | ((uint32_t)resp.nmove << 5);
        for (int i = 0; i < resp.ncopy; i++) *q++ = resp.copy_handles[i];
        for (int i = 0; i < resp.nmove; i++) *q++ = resp.move_handles[i];
    }
    uint32_t *out = (uint32_t *)(((uintptr_t)q + 15) & ~(uintptr_t)15);
    if (dom) {
        out[0] = (uint32_t)ndomain_out;
        out += 4;
    }
    memcpy(out, "SFCO", 4);
    out[1] = 0;
    out[2] = resp.result;
    out[3] = 0;
    memcpy(out + 4, resp.data, resp.data_size);
    if (dom)
        for (int i = 0; i < ndomain_out; i++) out[4 + (resp.data_size + 3) / 4 + i] = domain_out[i];
    return NXRT_R_OK;
}

uint32_t nxrt_ipc_handle_request(uint64_t msg_addr, uint64_t msg_size, uint32_t h) {
    COUNT(n_ipc);
    Session *sess = nxrt_session_get(h);
    if (!sess) {
        LOG("[ipc] SendSyncRequest on bad handle %x\n", h);
        return NXRT_R_INVALID_HANDLE;
    }
    uint32_t *msg = nxrt_g2h(msg_addr);
    if (msg_size > 0x10000) msg_size = 0x10000;
    uint32_t cap = (uint32_t)(msg_size / 4);
    uint32_t r;
    if (cap < 16) { COUNT(n_ipc_limit); LOG("[ipc] message buffer of %llu bytes\n", U(msg_size)); r = NXRT_R_OUT_OF_RESOURCE; }
    else if (__builtin_expect(nxrt_trace_on, 0)) {
        uint8_t in[0x100];
        uint32_t n = cap * 4 < sizeof in ? cap * 4 : (uint32_t)sizeof in;
        memcpy(in, msg, n);
        char nm[48];   // (a request that closes the session may free the service and its name: copy it first)
        snprintf(nm, sizeof nm, "%s", sess->named ? sess->named->name : "?");
        r = handle(sess, msg, cap, h);
        nxrt_trace_ipc(h, nm, r, in, n, msg, n);
    } else r = handle(sess, msg, cap, h);
    nxrt_session_put(sess);
    return r;
}
