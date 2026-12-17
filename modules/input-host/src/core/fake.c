// src/core/fake.c: the fake back end (inputhost_test.h) and the replay back end. Pads driven by calls, every output
// command recorded; a replay feeds a trace through the same seam. No back-end header.
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "internal.h"

#define FAKE_MAX 16
typedef struct FakePad {
    struct InputhostFake *f;
    uint32_t fake_id, id;
    _Atomic int closed, armed, in_flight, close_req;
    int wait_ms, index;
} FakePad;
struct InputhostFake {
    InputhostInstance *ih;
    InputhostFakeHooks hooks;
    FakePad pad[FAKE_MAX];
    _Atomic int rumble_calls, rumble_bad, device_stops, stop_half, last_stop_pad;
    _Atomic int last_low, last_high, last_ms;
};

static void sleep_ms(int ms) { struct timespec ts = {0, ms * 1000000L}; nanosleep(&ts, NULL); }

static int op_rumble(void *dev, uint16_t lo, uint16_t hi, uint32_t ms) {
    FakePad *p = dev;
    InputhostFake *f = p->f;
    if (p->closed) f->rumble_bad++;
    // a device-level stop is the pair (1, 1, 0) (0, 0, 0): counted apart, not shown to the rumble observer
    if (lo == 1 && hi == 1 && ms == 0) { f->stop_half = 1; return 0; }
    if (f->stop_half) {
        f->stop_half = 0;
        if (!(lo | hi | ms)) {
            f->device_stops++;
            f->last_stop_pad = (int)p->fake_id;
            f->last_low = 0;
            f->last_high = 0;
            f->last_ms = 0;
            return 0;
        }
    }
    f->rumble_calls++;
    if (p->armed) {   // (b01: stay inside the device call until the event thread asks for the removal)
        p->in_flight = 1;
        for (int t = 0; t < p->wait_ms && !p->close_req; t++) sleep_ms(1);
        sleep_ms(5);   // (the removal is now waiting on the device lock, if the core has one)
        p->armed = 0;
        p->in_flight = 0;
    }
    f->last_low = lo;
    f->last_high = hi;
    f->last_ms = (int)ms;
    if (f->hooks.on_rumble) f->hooks.on_rumble(f->hooks.ctx, p->fake_id, lo, hi, ms);
    return 0;
}
static int op_index(void *dev, int index) {
    FakePad *p = dev;
    p->index = index;
    if (p->f->hooks.on_index) p->f->hooks.on_index(p->f->hooks.ctx, p->fake_id, index);
    return 0;
}
static void op_close(void *dev) {
    FakePad *p = dev;
    if (p->in_flight) p->f->rumble_bad++;   // (a close while a rumble call runs on another thread)
    p->closed = 1;
}
static const InputhostDeviceOps k_ops = {sizeof(InputhostDeviceOps), op_rumble, op_index, op_close};

API InputhostFake *inputhost_fake_create(InputhostInstance *ih, const InputhostFakeHooks *hooks) {
    if (!ih) return NULL;
    InputhostFake *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->ih = ih;
    if (hooks) f->hooks = *hooks;
    for (int i = 0; i < FAKE_MAX; i++) f->pad[i].index = -1;
    return f;
}
static FakePad *fp(InputhostFake *f, uint32_t fake_id) {
    if (!f) return NULL;
    for (int i = 0; i < FAKE_MAX; i++) if (f->pad[i].id && f->pad[i].fake_id == fake_id) return &f->pad[i];
    return NULL;
}
API void inputhost_fake_destroy(InputhostFake *f) {
    if (!f) return;
    for (int i = 0; i < FAKE_MAX; i++) if (f->pad[i].id && !f->pad[i].closed) inputhost_be_remove(f->ih, f->pad[i].id);
    free(f);
}
API uint32_t inputhost_fake_pad_add(InputhostFake *f, uint32_t fake_id, const InputhostFakePad *d) {
    if (!f || !d || d->size < sizeof *d || fp(f, fake_id)) return 0;
    FakePad *p = NULL;
    for (int i = 0; i < FAKE_MAX && !p; i++) if (!f->pad[i].id || f->pad[i].closed) p = &f->pad[i];
    if (!p) return 0;
    memset(p, 0, sizeof *p);
    p->f = f, p->fake_id = fake_id, p->index = -1;
    InputhostDeviceInfo info = {sizeof info};
    info.dev_class = INPUTHOST_DEV_PAD, info.family = d->family, info.caps = d->caps, info.flags = d->flags;
    info.vendor = d->vendor, info.product = d->product;
    snprintf(info.name, sizeof info.name, "%s", d->name ? d->name : "Fake pad");
    snprintf(info.model, sizeof info.model, "%04x:%04x", d->vendor, d->product);
    snprintf(info.identity, sizeof info.identity, "%04x:%04x/%s", d->vendor, d->product,
             d->serial ? d->serial : d->path ? d->path : "fake");
    uint32_t id = 0;
    p->id = 1;   // (reserve the slot while adding: the core may call op_index from inside be_add)
    if (inputhost_be_add(f->ih, &info, &k_ops, p, &id) != INPUTHOST_OK) { p->id = 0; return 0; }
    p->id = id;
    return id;
}
API int inputhost_fake_pad_remove(InputhostFake *f, uint32_t fake_id) {
    FakePad *p = fp(f, fake_id);
    if (!p || p->closed) return -1;
    p->close_req = 1;
    int r = inputhost_be_remove(f->ih, p->id);
    p->id = 0;
    return r;
}
API int inputhost_fake_button(InputhostFake *f, uint32_t fake_id, int code, int down) {
    FakePad *p = fp(f, fake_id);
    if (!p || p->closed) return -1;
    if (code == INPUTHOST_PADH_LTRIGGER || code == INPUTHOST_PADH_RTRIGGER)
        return inputhost_be_axis(f->ih, p->id, code == INPUTHOST_PADH_LTRIGGER ? INPUTHOST_AXIS_LT : INPUTHOST_AXIS_RT, down ? 32767 : 0, 0);
    return inputhost_be_button(f->ih, p->id, code, down, 0);
}
API int inputhost_fake_axis(InputhostFake *f, uint32_t fake_id, int axis, int value) {
    FakePad *p = fp(f, fake_id);
    if (!p || p->closed) return -1;
    return inputhost_be_axis(f->ih, p->id, axis, value, 0);
}
API int inputhost_fake_sensor(InputhostFake *f, uint32_t fake_id, int kind, const float v[3]) {
    FakePad *p = fp(f, fake_id);
    if (!p || p->closed) return -1;
    return inputhost_be_sensor(f->ih, p->id, kind, v, 0);
}
API int inputhost_fake_touchpad(InputhostFake *f, uint32_t fake_id, int touchpad, int ntouchpads, int finger, int down, float x, float y) {
    FakePad *p = fp(f, fake_id);
    if (!p || p->closed) return -1;
    return inputhost_be_touchpad(f->ih, p->id, touchpad, ntouchpads, finger, down, x, y, 0);
}
API int inputhost_fake_key(InputhostFake *f, int usage, int down) { return f ? inputhost_be_key(f->ih, 0, usage, down, 0, 0) : -1; }
API int inputhost_fake_touch(InputhostFake *f, uint32_t id, int finger, int phase, float x, float y) {
    return f ? inputhost_be_touch(f->ih, id, finger, phase, x, y, 1.0f, 0) : -1;
}
API uint32_t inputhost_fake_device_id(InputhostFake *f, uint32_t fake_id) { FakePad *p = fp(f, fake_id); return p ? p->id : 0; }
API void inputhost_fake_stats(InputhostFake *f, InputhostFakeStats *o) {
    if (!f || !o) return;
    o->rumble_calls = f->rumble_calls, o->rumble_bad = f->rumble_bad;
    o->device_stops = f->device_stops, o->last_stop_pad = f->last_stop_pad;
    o->last_low = f->last_low, o->last_high = f->last_high, o->last_ms = f->last_ms;
}
API int inputhost_fake_index(InputhostFake *f, uint32_t fake_id) {
    if (!f) return -1;
    for (int i = 0; i < FAKE_MAX; i++) if (f->pad[i].fake_id == fake_id && (f->pad[i].id || f->pad[i].closed)) return f->pad[i].index;
    return -1;
}
API void inputhost_fake_race_arm(InputhostFake *f, uint32_t fake_id, int wait_ms) {
    FakePad *p = fp(f, fake_id);
    if (!p) return;
    p->wait_ms = wait_ms;
    p->close_req = 0;
    p->armed = 1;
}
API int inputhost_fake_race_entered(InputhostFake *f, int timeout_ms) {
    for (int t = 0; t < timeout_ms; t++) {
        for (int i = 0; i < FAKE_MAX; i++) if (f->pad[i].in_flight) return 1;
        sleep_ms(1);
    }
    return 0;
}

// ---------------------------------------------------------------- replay
struct InputhostReplay {
    InputhostInstance *ih;
    char *text, *cur;
    uint32_t map_trace[FAKE_MAX], map_id[FAKE_MAX];
    InputhostDeviceInfo info[FAKE_MAX];
    int ndev;
};
static int rop_rumble(void *d, uint16_t l, uint16_t h, uint32_t ms) { (void)d, (void)l, (void)h, (void)ms; return 0; }
static const InputhostDeviceOps k_rops = {sizeof(InputhostDeviceOps), rop_rumble, NULL, NULL};
static uint32_t rmap(InputhostReplay *r, uint32_t n) {
    for (int i = 0; i < r->ndev; i++) if (r->map_trace[i] == n) return r->map_id[i];
    return 0;
}
API InputhostReplay *inputhost_replay_open(InputhostInstance *ih, const char *text) {
    if (!ih || !text || strncmp(text, "# inputhost-trace 1", 19)) {
        if (ih) { ih__log(ih, 0, "[inputhost] replay: not an input-host trace (want \"# inputhost-trace 1\")\n"); ih__flush(ih); }
        return NULL;
    }
    InputhostReplay *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->ih = ih, r->text = strdup(text), r->cur = r->text;
    return r;
}
API long inputhost_replay_step(InputhostReplay *r, uint64_t *t_ms_out) {
    if (!r) return -1;
    while (r->cur && *r->cur) {
        char *line = r->cur, *nl = strchr(line, '\n');
        if (nl) *nl = 0, r->cur = nl + 1; else r->cur = NULL;
        if (!*line || *line == '#') continue;
        if (!strncmp(line, "dev ", 4)) {   // dev <n> <class> <family> <caps> <vvvv:pppp> <name>
            unsigned n, cls, fam, caps, v, p;
            int off = 0;
            if (r->ndev >= FAKE_MAX || sscanf(line, "dev %u %u %u %u %x:%x %n", &n, &cls, &fam, &caps, &v, &p, &off) < 6) goto bad;
            InputhostDeviceInfo *in = &r->info[r->ndev];
            *in = (InputhostDeviceInfo){sizeof *in};
            in->dev_class = cls, in->family = fam, in->caps = caps, in->flags = INPUTHOST_DEVF_SYNTHETIC;
            in->vendor = (uint16_t)v, in->product = (uint16_t)p;
            snprintf(in->name, sizeof in->name, "%s", line + off);
            snprintf(in->model, sizeof in->model, "%04x:%04x", v, p);
            snprintf(in->identity, sizeof in->identity, "%04x:%04x/trace%u", v, p, n);
            r->map_trace[r->ndev++] = n;
            continue;
        }
        unsigned long long t;
        char kind[16];
        int off = 0;
        if (sscanf(line, "%llu %15s %n", &t, kind, &off) < 2) goto bad;
        const char *a = line + off;
        uint64_t tn = t * 1000000ull;
        unsigned n;
        int x, y;
        if (!strcmp(kind, "frame")) { if (t_ms_out) *t_ms_out = t; return atol(a); }
        if (!strcmp(kind, "add") && sscanf(a, "%u", &n) == 1) {
            int k = -1;
            for (int i = 0; i < r->ndev; i++) if (r->map_trace[i] == n) k = i;
            if (k < 0 || inputhost_be_add(r->ih, &r->info[k], &k_rops, r, &r->map_id[k]) != INPUTHOST_OK) goto bad;
        } else if (!strcmp(kind, "remove") && sscanf(a, "%u", &n) == 1) inputhost_be_remove(r->ih, rmap(r, n));
        else if (!strcmp(kind, "btn") && sscanf(a, "%u %d %d", &n, &x, &y) == 3) inputhost_be_button(r->ih, rmap(r, n), x, y, tn);
        else if (!strcmp(kind, "axis") && sscanf(a, "%u %d %d", &n, &x, &y) == 3) inputhost_be_axis(r->ih, rmap(r, n), x, y, tn);
        else if (!strcmp(kind, "tpad")) {   // tpad <n> <touchpad> <ntouchpads> <finger> <down> <x> <y>
            int pad, npads, finger, down;
            float fx, fy;
            if (sscanf(a, "%u %d %d %d %d %f %f", &n, &pad, &npads, &finger, &down, &fx, &fy) != 7) goto bad;
            inputhost_be_touchpad(r->ih, rmap(r, n), pad, npads, finger, down, fx, fy, tn);
        } else if (!strcmp(kind, "key") && sscanf(a, "%d %d", &x, &y) == 2) {
            uint32_t kid = 0;   // (trace keys are synthetic: a replay is exempt from the user-input block)
            for (int i = 0; i < r->ndev && !kid; i++) if (r->info[i].dev_class == INPUTHOST_DEV_KEYBOARD) kid = r->map_id[i];
            inputhost_be_key(r->ih, kid, x, y, 0, tn);
        } else goto bad;
        continue;
    bad:
        ih__log(r->ih, 0, "[inputhost] replay: bad line \"%s\"\n", line);
        ih__flush(r->ih);
        return -1;
    }
    return -1;
}
API void inputhost_replay_close(InputhostReplay *r) {
    if (!r) return;
    free(r->text);
    free(r);
}
