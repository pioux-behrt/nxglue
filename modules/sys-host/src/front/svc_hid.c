// src/front/svc_hid.c: hid, hid:sys, set, set:sys (CONTRACTS 4.17). SPDX-License-Identifier: MIT
// hid: the shared memory (0x40000; the input state itself is answered at the SDK level by input-host's rows), the
// NpadJoyHoldType (also written to the Npad condition block SDK 20 reads from the shared memory: +0x3E200, +0x08 hold
// type u32, +0x0C initialized u8), the vibration values to the port's hook (input-host's router). set: the language
// and region syshost_system answers (CONTRACTS 6.2). Command ids after Switchbrew's HID and Settings services pages.
#include <stdio.h>
#include "svc.h"

#define HID_NPAD_CONDITION 0x3E200u

static void hid_condition_write(struct SyshostSvc *s) {   // (s->lock)
    if (!s->hid_map) return;
    memcpy(s->hid_map + HID_NPAD_CONDITION + 0x08, &s->hold_type, 4);
    s->hid_map[HID_NPAD_CONDITION + 0x0C] = 1;
}
static void hid_on_map(void *user, void *host, uint64_t size) {
    SyshostInstance *inst = (SyshostInstance *)user;
    struct SyshostSvc *s = inst->svc;
    pthread_mutex_lock(&s->lock);
    s->hid_map = size >= HH_HID_SHMEM ? (uint8_t *)host : NULL;
    hid_condition_write(s);
    pthread_mutex_unlock(&s->lock);
}
void hh_hid_reset(SyshostInstance *inst) {
    struct SyshostSvc *s = inst->svc;
    pthread_mutex_lock(&s->lock);
    s->hid_shmem = 0, s->hid_map = NULL, s->hold_type = 0;
    pthread_mutex_unlock(&s->lock);
}

static void applet_resource(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    struct SyshostSvc *s = inst->svc;
    if (req->cmd != 0) { hh_ok_log(inst, "IAppletResource", req, resp); return; }
    pthread_mutex_lock(&s->lock);   // GetSharedMemoryHandle (one block per boot)
    int make = !s->hid_shmem && inst->host.shmem_create;
    pthread_mutex_unlock(&s->lock);
    if (make) {
        uint32_t h = inst->host.shmem_create(inst->host.ctx, HH_HID_SHMEM, hid_on_map, inst);
        pthread_mutex_lock(&s->lock);
        if (!s->hid_shmem) s->hid_shmem = h;
        pthread_mutex_unlock(&s->lock);
    }
    hh_copy_handle(resp, s->hid_shmem);
}
static const HhIface k_applet_resource = {"IAppletResource", applet_resource, NULL};

static void vibrate(struct SyshostSvc *s, uint32_t handle, float lo, float hi) {
    if (s->cfg.vibration) s->cfg.vibration(s->cfg.ctx, handle, lo, hi);
    else if (s->def.vibration) s->def.vibration(s->def.ctx, handle, lo, hi);   // (syshost_services_defaults: input-host's router)
}

static void hid(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    struct SyshostSvc *s = inst->svc;
    switch (req->cmd) {
    case 0: hh_return(inst, resp, &k_applet_resource, NULL); break;   // CreateAppletResource
    case 40: case 106: hh_copy_handle(resp, hh_event(inst)); break;   // AcquireXpadIdEventHandle, AcquireNpadStyleSetUpdateEventHandle
    case 101: hh_out32(resp, 0, 0x1F); break;                         // GetSupportedNpadStyleSet
    case 120:                                                          // SetNpadJoyHoldType(aruid, type)
        pthread_mutex_lock(&s->lock);
        s->hold_type = (uint32_t)IN64(8);
        hid_condition_write(s);
        pthread_mutex_unlock(&s->lock);
        break;
    case 121: hh_out64(resp, 0, s->hold_type); break;                  // GetNpadJoyHoldType
    case 129: hh_out64(resp, 0, 0); break;                             // GetNpadHandheldActivationMode
    case 200: hh_size(resp, 0x10), hh_out32(resp, 0, 1); break;        // GetVibrationDeviceInfo: linear resonant actuator
    case 201: {   // SendVibrationValue(handle, VibrationValue{amp low, freq low, amp high, freq high})
        float v[4];
        uint64_t a = IN64(4), b = IN64(12);
        memcpy(v, &a, 8), memcpy(v + 2, &b, 8);
        vibrate(s, IN32(0), v[0], v[2]);
        break;
    }
    case 206: {   // SendVibrationValues(aruid): handles (A 0), values (A 1)
        const SyshostBuf *hb = hh_in_buf(req, 0), *vb = hh_in_buf(req, 1);
        const uint8_t *h = (const uint8_t *)hh_buf(inst, hb, 0), *v = (const uint8_t *)hh_buf(inst, vb, 0);
        if (!h || !v) break;
        for (uint64_t i = 0; i < hb->size / 4 && (i + 1) * 16 <= vb->size; i++) {
            uint32_t handle;
            float f[4];
            memcpy(&handle, h + i * 4, 4), memcpy(f, v + i * 16, 16);
            vibrate(s, handle, f[0], f[2]);
        }
        break;
    }
    default: break;   // Activate* / Set* / the vibration bookkeeping (202, 203, 207-209): accepted
    }
}
const HhIface hh_hid = {"hid", hid, NULL};
static void hid_sys(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    hh_ok_log(inst, "hid:sys", req, resp);
}
const HhIface hh_hid_sys = {"hid:sys", hid_sys, NULL};

// ---- set: the console's language list (index = the Language id, as MakeLanguageCode takes it)
static const char *const k_lang[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW",
                                     "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"};
#define NLANG ((int)(sizeof k_lang / sizeof k_lang[0]))
static uint64_t lang_code(const char *l) {
    uint64_t v = 0;
    size_t n = strlen(l);
    memcpy(&v, l, n < 8 ? n : 8);
    return v;
}
static void language_list(SyshostInstance *inst, const SyshostReq *req, SyshostResp *resp, int max) {
    const SyshostBuf *b = hh_out_buf(req, 0);
    uint8_t *out = (uint8_t *)hh_buf(inst, b, 1);
    int n = 0;
    for (; out && n < max && n < NLANG && (uint64_t)(n + 1) * 8 <= b->size; n++) {
        uint64_t c = lang_code(k_lang[n]);
        memcpy(out + n * 8, &c, 8);
    }
    hh_out32(resp, 0, (uint32_t)n);
}
static void system_of(SyshostInstance *inst, SyshostSystem *sys) {
    memset(sys, 0, sizeof *sys);
    sys->size = sizeof *sys;
    if (syshost_system(inst, sys) != SYSHOST_OK) {
        snprintf(sys->language, sizeof sys->language, "en-US");
        sys->language_code = lang_code("en-US"), sys->region = 1;
    }
}
static void set(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    SyshostSystem sys;
    switch (req->cmd) {
    case 0: system_of(inst, &sys), hh_out64(resp, 0, sys.language_code); break;   // GetLanguageCode
    case 1: language_list(inst, req, resp, 15); break;                            // GetAvailableLanguageCodes
    case 2: {                                                                     // MakeLanguageCode(Language)
        uint32_t i = IN32(0);
        hh_out64(resp, 0, i < (uint32_t)NLANG ? lang_code(k_lang[i]) : 0);
        break;
    }
    case 3: hh_out32(resp, 0, 15); break;                                         // GetAvailableLanguageCodeCount
    case 4: system_of(inst, &sys), hh_out32(resp, 0, (uint32_t)sys.region); break;   // GetRegionCode
    case 5: language_list(inst, req, resp, NLANG); break;                         // GetAvailableLanguageCodes2
    case 6: hh_out32(resp, 0, NLANG); break;                                      // GetAvailableLanguageCodeCount2
    case 8: hh_out8(resp, 0, 0); break;                                           // GetQuestFlag
    default: hh_ok_log(inst, "set", req, resp);
    }
}
const HhIface hh_set = {"set", set, NULL};
static void set_sys(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    switch (req->cmd) {
    case 3: case 4: {   // GetFirmwareVersion(2) -> B 0x100: 8.1.0
        const SyshostBuf *b = hh_out_buf(req, 0);
        uint8_t *v = b && b->size >= 0x100 ? (uint8_t *)hh_buf(inst, b, 1) : NULL;
        if (!v) break;
        memset(v, 0, 0x100);
        v[0] = 8, v[1] = 1, v[2] = 0, v[4] = 8, v[5] = 1, v[6] = 0;
        memcpy(v + 0x68, "8.1.0", 6);
        memcpy(v + 0x80, "8.1.0-1.0", 10);
        break;
    }
    case 23: hh_out32(resp, 0, 1); break;   // GetColorSetId: dark
    default: hh_ok_log(inst, "set:sys", req, resp);
    }
}
const HhIface hh_set_sys = {"set:sys", set_sys, NULL};
