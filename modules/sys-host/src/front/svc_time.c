// src/front/svc_time.c: time:u, time:a, time:s (CONTRACTS 4.17). SPDX-License-Identifier: MIT
// The system clocks are the host's wall clock (the back-end clock: tests run it on virtual time); the steady clock
// counts seconds of the monotonic clock; the shared memory holds the steady-clock context and the local / network
// system-clock contexts (LockFreeAtomicType: u32 counter, then the value) at 0x00 / 0x38 / 0x80, automatic correction
// at 0xC8. ITimeZoneService answers with the host's own rules (localtime / mktime). Layouts after Switchbrew's
// Time services page and Ryujinx's Services/Time (MIT).
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#include <time.h>
#include "svc.h"

static const uint8_t k_clock_uuid[16] = {0x4c, 0x41, 0x52, 0x65, 0x63, 0x6f, 0x6d, 0x70, 1, 2, 3, 4, 5, 6, 7, 8};

static int64_t wall_s(SyshostInstance *inst) {
    const SyshostBackClock *c = inst->back.clock;
    return c && c->wall_s ? c->wall_s(c->ctx) : (int64_t)time(NULL);
}
static int64_t steady_s(SyshostInstance *inst) {
    const SyshostBackClock *c = inst->back.clock;
    return c && c->monotonic_ns ? (int64_t)(c->monotonic_ns(c->ctx) / 1000000000ull) : 0;
}
static void system_context(SyshostInstance *inst, uint8_t *p) {   // SystemClockContext 0x20 {offset, steady point}
    int64_t st = steady_s(inst), off = wall_s(inst) - st;
    memcpy(p, &off, 8), memcpy(p + 8, &st, 8), memcpy(p + 0x10, k_clock_uuid, 16);
}

static void time_on_map(void *user, void *host, uint64_t size) {
    SyshostInstance *inst = (SyshostInstance *)user;
    uint8_t *m = (uint8_t *)host;
    if (!m || size < HH_TIME_SHMEM) return;
    memset(m, 0, 0x100);
    memcpy(m + 0x10, k_clock_uuid, 16);   // steady clock context {u64 internal offset 0, uuid}
    system_context(inst, m + 0x40);       // local system clock
    system_context(inst, m + 0x88);       // network system clock
    syshost__log(inst, SYSHOST_LOG_INFO, "[time] shared memory mapped");
}
void hh_time_reset(SyshostInstance *inst) {
    struct SyshostSvc *s = inst->svc;
    pthread_mutex_lock(&s->lock);
    s->time_shmem = 0;
    pthread_mutex_unlock(&s->lock);
}

static void system_clock(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    switch (req->cmd) {
    case 0: hh_out64(resp, 0, (uint64_t)wall_s(inst)); break;              // GetCurrentTime
    case 2: hh_size(resp, 0x20), system_context(inst, resp->data); break;   // GetSystemClockContext
    default: hh_ok_log(inst, "ISystemClock", req, resp);
    }
}
static const HhIface k_system_clock = {"ISystemClock", system_clock, NULL};

static void steady_clock(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    if (req->cmd == 0) {   // GetCurrentTimePoint {s64 seconds, uuid}
        hh_out64(resp, 0, (uint64_t)steady_s(inst));
        hh_out(resp, 8, k_clock_uuid, 16);
    } else hh_out64(resp, 0, 0);
}
static const HhIface k_steady_clock = {"ISteadyClock", steady_clock, NULL};

// CalendarTime {u16 year, u8 month, day, hour, minute, second} + CalendarAdditionalInfo {u32 wday, u32 yday,
// char abbreviation[8], u32 is_dst, s32 utc offset}: 0x20 bytes from offset 0
static void to_calendar(int64_t t, SyshostResp *resp, int utc) {
    time_t tt = (time_t)t;
    struct tm tm;
#ifdef _WIN32
    if (utc ? gmtime_s(&tm, &tt) : localtime_s(&tm, &tt)) memset(&tm, 0, sizeof tm);
    struct tm g;
    gmtime_s(&g, &tt);
    long gmtoff = (long)difftime(_mkgmtime(&tm), _mkgmtime(&g));
    const char *zone = utc ? "UTC" : "LCL";
#else
    if (!(utc ? gmtime_r(&tt, &tm) : localtime_r(&tt, &tm))) memset(&tm, 0, sizeof tm);
    long gmtoff = tm.tm_gmtoff;
    const char *zone = utc || !tm.tm_zone ? "UTC" : tm.tm_zone;
#endif
    hh_size(resp, 0x20);
    uint8_t *o = resp->data;
    uint16_t y = (uint16_t)(tm.tm_year + 1900);
    memcpy(o, &y, 2);
    o[2] = (uint8_t)(tm.tm_mon + 1), o[3] = (uint8_t)tm.tm_mday, o[4] = (uint8_t)tm.tm_hour, o[5] = (uint8_t)tm.tm_min;
    o[6] = (uint8_t)tm.tm_sec;
    uint32_t wd = (uint32_t)tm.tm_wday, yd = (uint32_t)tm.tm_yday, dst = tm.tm_isdst > 0;
    int32_t off = utc ? 0 : (int32_t)gmtoff;
    memcpy(o + 8, &wd, 4), memcpy(o + 12, &yd, 4);
    memset(o + 16, 0, 8);
    memcpy(o + 16, zone, strlen(zone) < 7 ? strlen(zone) : 7);
    memcpy(o + 24, &dst, 4), memcpy(o + 28, &off, 4);
}

static void timezone_service(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    switch (req->cmd) {
    case 0: hh_size(resp, 0x24), memcpy(resp->data, "UTC", 4); break;   // GetDeviceLocationName
    case 100: to_calendar((int64_t)IN64(0), resp, 1); break;            // ToCalendarTime(time, rule buffer)
    case 101: to_calendar((int64_t)IN64(0), resp, 0); break;            // ToCalendarTimeWithMyRule
    case 201: {                                                         // ToPosixTimeWithMyRule(CalendarTime) -> count, B
        struct tm tm;
        memset(&tm, 0, sizeof tm);
        tm.tm_year = (int)hh_in(req, 0, 2) - 1900, tm.tm_mon = (int)hh_in(req, 2, 1) - 1, tm.tm_mday = (int)hh_in(req, 3, 1);
        tm.tm_hour = (int)hh_in(req, 4, 1), tm.tm_min = (int)hh_in(req, 5, 1), tm.tm_sec = (int)hh_in(req, 6, 1), tm.tm_isdst = -1;
        int64_t t = (int64_t)mktime(&tm);
        const SyshostBuf *b = hh_out_buf(req, 0);
        uint8_t *p = b && b->size >= 8 ? (uint8_t *)hh_buf(inst, b, 1) : NULL;
        if (p) memcpy(p, &t, 8);
        hh_out32(resp, 0, p ? 1 : 0);
        break;
    }
    default: hh_ok_log(inst, "ITimeZoneService", req, resp);
    }
}
static const HhIface k_timezone = {"ITimeZoneService", timezone_service, NULL};

static void static_service(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    struct SyshostSvc *s = inst->svc;
    switch (req->cmd) {
    case 0: case 1: case 4: case 5: hh_return(inst, resp, &k_system_clock, NULL); break;   // the system clocks
    case 2: hh_return(inst, resp, &k_steady_clock, NULL); break;                       // GetStandardSteadyClock
    case 3: hh_return(inst, resp, &k_timezone, NULL); break;                           // GetTimeZoneService
    case 20: {                                                                         // GetSharedMemoryNativeHandle
        pthread_mutex_lock(&s->lock);
        int make = !s->time_shmem && inst->host.shmem_create;
        pthread_mutex_unlock(&s->lock);
        if (make) {
            uint32_t h = inst->host.shmem_create(inst->host.ctx, HH_TIME_SHMEM, time_on_map, inst);
            pthread_mutex_lock(&s->lock);
            if (!s->time_shmem) s->time_shmem = h;
            pthread_mutex_unlock(&s->lock);
        }
        hh_copy_handle(resp, s->time_shmem);
        break;
    }
    case 100: case 101: hh_out8(resp, 0, 0); break;   // IsStandardUserSystemClockAutomaticCorrectionEnabled, ...
    default: hh_ok_log(inst, "IStaticService", req, resp);
    }
}
const HhIface hh_time = {"time", static_service, NULL};
