// src/front/svc_am.c: appletOE (the application's applet proxy), apm, lm (CONTRACTS 4.17). SPDX-License-Identifier: MIT
// The message queue starts with FocusStateChanged (the game is in focus, docked, boost mode); PopLaunchParameter hands
// the preselected user once; GetDesiredLanguage is syshost_system's language (the menu row / OS locale, 6.2); Exit
// is the port's quit hook. Command ids after Switchbrew's Applet Manager services page.
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include "svc.h"
#include "syshost_account.h"

#define AM_NO_DATA HH_RC(128, 2)
#define AM_NO_MESSAGE HH_RC(128, 3)
#define MSG_FOCUS_STATE_CHANGED 15

static void am_init_locked(SyshostInstance *inst, struct SyshostSvc *s) {   // (s->lock) once per boot
    if (s->msg_event || !inst->host.event_create) return;
    s->msg_event = inst->host.event_create(inst->host.ctx, &s->msg_readable);
    s->nmsg = 0;
    s->msg[s->nmsg++] = MSG_FOCUS_STATE_CHANGED;
    if (s->msg_event && inst->host.event_signal) inst->host.event_signal(inst->host.ctx, s->msg_event);
}

static uint32_t am_signaled_event(SyshostInstance *inst) {   // a fresh event, signalled: its readable handle (0: none)
    uint32_t r = 0, id = inst->host.event_create ? inst->host.event_create(inst->host.ctx, &r) : 0;
    if (id && inst->host.event_signal) inst->host.event_signal(inst->host.ctx, id);
    return r;
}

void hh_am_reset(SyshostInstance *inst) {
    struct SyshostSvc *s = inst->svc;
    pthread_mutex_lock(&s->lock);
    s->msg_event = s->msg_readable = 0;
    s->nmsg = 0;
    s->preselected_popped = 0;
    pthread_mutex_unlock(&s->lock);
}

static void common_state_getter(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    struct SyshostSvc *s = inst->svc;
    switch (req->cmd) {
    case 0:   // GetEventHandle
        pthread_mutex_lock(&s->lock);
        am_init_locked(inst, s);
        hh_copy_handle(resp, s->msg_readable);
        pthread_mutex_unlock(&s->lock);
        break;
    case 1:   // ReceiveMessage
        pthread_mutex_lock(&s->lock);
        am_init_locked(inst, s);
        if (s->nmsg) {
            hh_out32(resp, 0, s->msg[0]);
            memmove(s->msg, s->msg + 1, (size_t)--s->nmsg * sizeof s->msg[0]);
            if (!s->nmsg && s->msg_event && inst->host.event_clear) inst->host.event_clear(inst->host.ctx, s->msg_event);
        } else resp->result = AM_NO_MESSAGE;
        pthread_mutex_unlock(&s->lock);
        break;
    case 5: hh_out8(resp, 0, 1); break;    // GetOperationMode: docked
    case 6: hh_out32(resp, 0, 1); break;   // GetPerformanceMode: boost
    case 8: hh_out8(resp, 0, 0); break;    // GetBootMode
    case 9: hh_out8(resp, 0, 1); break;    // GetCurrentFocusState: in focus
    case 13: case 61: hh_copy_handle(resp, hh_event(inst)); break;   // GetDefaultDisplayResolutionChangeEvent, ...
    case 60: {   // GetDefaultDisplayResolution (docked): 1920x1080; the width NXGLUE_DEBUG_FACT=display_w (the ports' NXGLUE_DEBUG_FACT=display_w)
        const char *w = syshost__setting(inst, "NXGLUE_DEBUG_FACT:display_w");
        long v = w && *w ? strtol(w, NULL, 10) : 0;
        hh_out32(resp, 0, v > 0 && v <= 16384 ? (uint32_t)v : 1920), hh_out32(resp, 4, 1080);
        break;
    }
    default: hh_ok_log(inst, "ICommonStateGetter", req, resp);
    }
}
static const HhIface k_common = {"ICommonStateGetter", common_state_getter, NULL};

static void self_controller(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    struct SyshostSvc *s = inst->svc;
    switch (req->cmd) {
    case 0:   // Exit
        syshost__log(inst, SYSHOST_LOG_INFO, "[am] the application requested exit");
        if (s->cfg.quit) s->cfg.quit(s->cfg.ctx, "the application requested exit");
        else if (s->def.quit) s->def.quit(s->def.ctx, "the application requested exit");   // (syshost_services_defaults)
        else exit(0);
        break;
    // GetLibraryAppletLaunchableEvent: signalled (a library applet may always start). nn::applet's CreateLibraryApplet
    // waits on it first: unsignalled, a game showing the controller strap guide waited forever
    case 9: hh_copy_handle(resp, am_signaled_event(inst)); break;
    case 40: hh_out64(resp, 0, 1); break;                  // CreateManagedDisplayLayer
    case 69: hh_out8(resp, 0, 0); break;                   // IsAutoSleepDisabled
    default: hh_ok_log(inst, "ISelfController", req, resp);
    }
}
static const HhIface k_self = {"ISelfController", self_controller, NULL};

static void window_controller(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    if (req->cmd == 1) hh_out64(resp, 0, 0x1234);   // GetAppletResourceUserId
    else hh_ok_log(inst, "IWindowController", req, resp);
}
static const HhIface k_window = {"IWindowController", window_controller, NULL};

static void generic_ok(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    hh_ok_log(inst, st ? (const char *)st : "am", req, resp);
}

// ---- IStorage / IStorageAccessor (launch parameters): both hold one reference to the bytes
typedef struct AmStorage { atomic_int refs; uint64_t size; uint8_t data[]; } AmStorage;
static void storage_release(SyshostInstance *inst, void *st) {
    (void)inst;
    AmStorage *a = (AmStorage *)st;
    if (a && atomic_fetch_sub(&a->refs, 1) == 1) free(a);
}
static void storage_accessor(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    AmStorage *a = (AmStorage *)st;
    uint64_t off = IN64(0);
    switch (req->cmd) {
    case 0: hh_out64(resp, 0, a->size); break;   // GetSize
    case 10: case 11: {                          // Write(offset, A) / Read(offset, B)
        const SyshostBuf *b = req->cmd == 10 ? hh_in_buf(req, 0) : hh_out_buf(req, 0);
        uint8_t *p = (uint8_t *)hh_buf(inst, b, req->cmd == 11);
        if (!p || off > a->size) { resp->result = HH_RC(128, 503); break; }   // (out of bounds)
        uint64_t n = b->size < a->size - off ? b->size : a->size - off;
        if (req->cmd == 10) memcpy(a->data + off, p, n);
        else memcpy(p, a->data + off, n);
        break;
    }
    default: hh_ok_log(inst, "IStorageAccessor", req, resp);
    }
}
static const HhIface k_accessor = {"IStorageAccessor", storage_accessor, storage_release};
static void storage(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    AmStorage *a = (AmStorage *)st;
    if (req->cmd == 0) {   // Open
        atomic_fetch_add(&a->refs, 1);
        hh_return(inst, resp, &k_accessor, a);
    } else hh_ok_log(inst, "IStorage", req, resp);
}
static const HhIface k_storage = {"IStorage", storage, storage_release};

static void application_functions(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    struct SyshostSvc *s = inst->svc;
    switch (req->cmd) {
    case 1: {   // PopLaunchParameter(kind): kind 2 PreselectedUser {magic, is_selected, uid}, once
        pthread_mutex_lock(&s->lock);
        int give = IN32(0) == 2 && !s->preselected_popped;
        if (give) s->preselected_popped = 1;
        pthread_mutex_unlock(&s->lock);
        if (!give) { resp->result = AM_NO_DATA; break; }
        AmStorage *a = (AmStorage *)calloc(1, sizeof *a + 0x88);
        if (!a) { resp->result = AM_NO_DATA; break; }
        atomic_init(&a->refs, 1);
        a->size = 0x88;
        uint32_t magic = 0xC79497CA, sel = 1;
        memcpy(a->data, &magic, 4), memcpy(a->data + 4, &sel, 4);
        syshost_account_local_user(a->data + 8);
        hh_return(inst, resp, &k_storage, a);
        break;
    }
    case 20: hh_out64(resp, 0, 0); break;   // EnsureSaveData
    case 21: {                              // GetDesiredLanguage: the language the game is told (6.2)
        SyshostSystem sys;
        memset(&sys, 0, sizeof sys);
        sys.size = sizeof sys;
        uint64_t code = syshost_system(inst, &sys) == SYSHOST_OK ? sys.language_code : 0x53552d6e65ull;   // "en-US"
        hh_out64(resp, 0, code);
        break;
    }
    case 23: {   // GetDisplayVersion: char[0x10]
        hh_size(resp, 0x10);
        memcpy(resp->data, s->ver, strlen(s->ver) < 0x10 ? strlen(s->ver) : 0x0f);
        break;
    }
    case 40: hh_out8(resp, 0, 0); break;   // NotifyRunning
    // GetGpuErrorDetectedSystemEvent, GetFriendInvitationStorageChannelEvent, GetHealthWarningDisappearedSystemEvent
    // (SDK 20's nn::oe::GetOperationMode init TryWaits on it: handle 0 would spin forever)
    case 130: case 140: case 210: hh_copy_handle(resp, hh_event(inst)); break;
    default: hh_ok_log(inst, "IApplicationFunctions", req, resp);
    }
}
static const HhIface k_appfn = {"IApplicationFunctions", application_functions, NULL};

// ---- ILibraryAppletCreator / ILibraryAppletAccessor: no applet runs. A created applet has finished at once: its
// state-changed and pop-out-data events are signalled, IsCompleted is true, GetResult is success, and the controller
// applet (id 0x0c) pops one ControllerSupportResultInfo {player_count 1, pad[3], selected npad id 0 (No1), result 0}
// (the pad the game already has); other applets have no out data. In-data storages are taken and dropped.
#define APPLET_CONTROLLER 0x0c
typedef struct AmApplet { uint32_t id; int popped; } AmApplet;
static AmStorage *am_storage_new(uint64_t size) {
    if (size > (64u << 20)) return NULL;
    AmStorage *a = (AmStorage *)calloc(1, sizeof *a + (size_t)size);
    if (a) atomic_init(&a->refs, 1), a->size = size;
    return a;
}
static void applet_release(SyshostInstance *inst, void *st) { (void)inst; free(st); }
static void applet_accessor(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    AmApplet *ap = (AmApplet *)st;
    switch (req->cmd) {
    case 0: case 105: hh_copy_handle(resp, am_signaled_event(inst)); break;   // GetAppletStateChangedEvent, GetPopOutDataEvent
    case 106: hh_copy_handle(resp, hh_event(inst)); break;                    // GetPopInteractiveOutDataEvent: never
    case 1: hh_out8(resp, 0, 1); break;                                       // IsCompleted
    case 101: {                                                               // PopOutData
        AmStorage *a = ap->id == APPLET_CONTROLLER && !ap->popped ? am_storage_new(0xc) : NULL;
        if (!a) { resp->result = AM_NO_DATA; break; }
        ap->popped = 1;
        a->data[0] = 1;   // player_count; selected id (npad No1 = 0) and result (0) stay zero
        hh_return(inst, resp, &k_storage, a);
        break;
    }
    case 103: resp->result = AM_NO_DATA; break;   // PopInteractiveOutData
    default: hh_ok_log(inst, "ILibraryAppletAccessor", req, resp);   // Start, GetResult, RequestExit, PushInData, ...
    }
}
static const HhIface k_applet = {"ILibraryAppletAccessor", applet_accessor, applet_release};
static void library_applet_creator(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    switch (req->cmd) {
    case 0: {   // CreateLibraryApplet(applet id, mode)
        AmApplet *ap = (AmApplet *)calloc(1, sizeof *ap);
        if (!ap) { resp->result = HH_RC(10, 1); break; }
        ap->id = IN32(0);
        syshost__log(inst, SYSHOST_LOG_INFO, "[am] library applet 0x%x: not run, reported finished", ap->id);
        hh_return(inst, resp, &k_applet, ap);
        break;
    }
    case 10: case 11: {   // CreateStorage(size), CreateTransferMemoryStorage(writable, size, handle): plain bytes
        AmStorage *a = am_storage_new(IN64(req->cmd == 10 ? 0 : 8));
        if (!a) { resp->result = HH_RC(128, 503); break; }
        hh_return(inst, resp, &k_storage, a);
        break;
    }
    default: hh_ok_log(inst, "ILibraryAppletCreator", req, resp);
    }
}
static const HhIface k_lac = {"ILibraryAppletCreator", library_applet_creator, NULL};

static const HhIface k_audio_ctl = {"IAudioController", generic_ok, NULL}, k_display_ctl = {"IDisplayController", generic_ok, NULL},
                     k_winding = {"IProcessWindingController", generic_ok, NULL}, k_debug = {"IDebugFunctions", generic_ok, NULL};
static void application_proxy(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    static const struct { uint32_t cmd; const HhIface *iface; void *name; } subs[] = {
        {0, &k_common, NULL}, {1, &k_self, NULL}, {2, &k_window, NULL}, {3, &k_audio_ctl, "IAudioController"},
        {4, &k_display_ctl, "IDisplayController"}, {10, &k_winding, "IProcessWindingController"},
        {11, &k_lac, "ILibraryAppletCreator"}, {20, &k_appfn, NULL}, {1000, &k_debug, "IDebugFunctions"},
    };
    for (size_t i = 0; i < sizeof subs / sizeof subs[0]; i++)
        if (subs[i].cmd == req->cmd) { hh_return(inst, resp, subs[i].iface, subs[i].name); return; }
    hh_ok_log(inst, "IApplicationProxy", req, resp);
}
static const HhIface k_proxy = {"IApplicationProxy", application_proxy, NULL};

static void applet_oe(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    struct SyshostSvc *s = inst->svc;
    pthread_mutex_lock(&s->lock);
    am_init_locked(inst, s);
    pthread_mutex_unlock(&s->lock);
    if (req->cmd == 0) hh_return(inst, resp, &k_proxy, NULL);   // OpenApplicationProxy
    else hh_ok_log(inst, "appletOE", req, resp);
}
const HhIface hh_applet_oe = {"appletOE", applet_oe, NULL};

// ---- apm: ISession (GetPerformanceConfiguration: the boost configuration)
static void apm_session(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    if (req->cmd == 1) hh_out32(resp, 0, 0x92220008);
    else hh_ok_log(inst, "apm:ISession", req, resp);
}
static const HhIface k_apm_session = {"apm:ISession", apm_session, NULL};
static void apm(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    if (req->cmd == 0) hh_return(inst, resp, &k_apm_session, NULL);   // OpenSession
    else if (req->cmd == 1) hh_out32(resp, 0, 1);                    // GetPerformanceMode: boost
    else hh_ok_log(inst, "apm", req, resp);
}
const HhIface hh_apm = {"apm", apm, NULL};

// ---- lm: the guest's log packets (a 0x18-byte header, then TLV chunks); the text chunks go to the log
static void lm_logger(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st, (void)resp;
    if (req->cmd != 0) return;
    const SyshostBuf *b = hh_in_buf(req, 0);
    const uint8_t *p = (const uint8_t *)hh_buf(inst, b, 0);
    if (!p || b->size <= 0x18) return;
    const uint8_t *end = p + b->size;
    p += 0x18;
    char line[1024];
    int n = 0;
    while (p + 2 <= end && n < (int)sizeof line - 1) {
        uint8_t key = p[0], len = p[1];
        p += 2;
        if (p + len > end) break;
        if (key == 2 || (key >= 4 && key <= 7))   // message, file, function, module, thread
            n += snprintf(line + n, sizeof line - (size_t)n, "%s%.*s", n ? " | " : "", len, (const char *)p);
        p += len;
    }
    if (n > 0) syshost__log(inst, SYSHOST_LOG_INFO, "[lm] %s", line);
}
static const HhIface k_logger = {"lm:ILogger", lm_logger, NULL};
static void lm(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st, (void)inst;
    if (req->cmd == 0) hh_return(inst, resp, &k_logger, NULL);   // OpenLogger
}
const HhIface hh_lm = {"lm", lm, NULL};
