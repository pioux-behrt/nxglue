// src/front/svc/audren_wire.c: the renderer's update sections as the client writes them: voices, mixes, effects, splitters (parsed into the core graph; moved, AH2). SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include "../front_internal.h"

static void delay_update(Graph *r, Effect *fx, const uint8_t *e) {
    const uint8_t *d = e + 0x20;
    uint16_t ch_max, ch;
    memcpy(&ch_max, d + 0xC, 2);
    memcpy(&ch, d + 0xE, 2);
    bool valid = (ch_max == 1 || ch_max == 2 || ch_max == 4 || ch_max == 6) && (ch == 1 || ch == 2 || ch == 4 || ch == 6) &&
                 ch <= ch_max;
    if (!valid) { fx->dl_ready = false; return; }
    bool changed = memcmp(fx->dl_raw, d, sizeof fx->dl_raw) != 0;  // (the status byte after it: not a parameter)
    memcpy(fx->dl_raw, d, sizeof fx->dl_raw);
    memcpy(fx->dl_in, d, 6);
    memcpy(fx->dl_out, d + 6, 6);
    if (e[1] || !fx->dl_ready || ch != fx->dl_ch) {  // new: delay lines as long as the maximum, then the delay
        uint32_t tmax, t, rate;
        memcpy(&tmax, d + 0x10, 4);
        memcpy(&t, d + 0x14, 4);
        memcpy(&rate, d + 0x18, 4);
        uint32_t sr = (rate >> 14) / 1000;  // (samples per ms)
        if (!sr || sr > 192 || tmax > 10000) { fx->dl_ready = false; return; }
        fx->dl_ch = ch;
        for (int c = 0; c < ch; c++) {
            dl_init(&fx->dl[c], sr, (float)tmax);
            dl_set(&fx->dl[c], (float)t);
            fx->dl_z[c] = 0;
        }
        delay_gains(fx);
        fx->dl_ready = true;
        if (r->log)
            LOGR(r, "[audren] delay init: ch %u, %u of max %u ms at %u kHz, gains in %.3f feedback %.3f out %.3f dry %.3f, spread "
                "%.3f, low pass %.3f", ch, t, tmax, sr, fx->dl_in_gain, fx->dl_fb_raw, fx->dl_out_gain, fx->dl_dry,
                1.0f - fx->dl_base / (fx->dl_fb ? fx->dl_fb : 1), fx->dl_lp_fb / 0.95f);
    } else if (changed) {
        delay_gains(fx);
    }
}

// Effect slot update from EffectInParameterVersion1 (0xC0 bytes: type, is_new, enabled, mix, buffers, order, data).
void audiohost__effect_update(Graph *r, Effect *fx, const uint8_t *e) {
    if (fx->type != e[0]) memset(&fx->rv.p, 0, sizeof fx->rv.p), fx->rv.ready = 0, fx->dl_ready = false;
    fx->type = e[0];
    fx->enabled = e[2];
    memcpy(&fx->mix_id, e + 4, 4);
    memcpy(&fx->order, e + 0x18, 4);
    if (fx->type == 3) { delay_update(r, fx, e); return; }
    if (fx->type == 2) {
        const uint8_t *d = e + 0x20;
        memcpy(fx->aux_in, d, 24);
        memcpy(fx->aux_out, d + 0x18, 24);
        memcpy(&fx->aux_ch, d + 0x30, 4);
        memcpy(&fx->aux_count, d + 0x38, 4);
        memcpy(&fx->aux_send, d + 0x40, 8);
        memcpy(&fx->aux_ret, d + 0x50, 8);
        if (fx->aux_ch > 24) fx->aux_ch = 0;
        return;
    }
    if (fx->type != 4) return;
    const uint8_t *d = e + 0x20;
    uint16_t ch_max, ch;
    memcpy(&ch_max, d + 12, 2);
    memcpy(&ch, d + 14, 2);
    if (ch_max != 1 && ch_max != 2 && ch_max != 4 && ch_max != 6) return;
    if (ch != 1 && ch != 2 && ch != 4 && ch != 6) return;
    if (e[1] || !fx->rv.ready) {
        memcpy(fx->rv.raw, d, sizeof fx->rv.raw);
        memcpy(&fx->rv.p, d, sizeof fx->rv.p);
        if (r->log)
            LOGR(r, "[audren] reverb init: ch %u rate %d early %d/%d pre %d late %d/%d decay %d hf %d col %d gains %d/%d/%d",
                ch, fx->rv.p.sample_rate, fx->rv.p.early_mode, fx->rv.p.early_gain, fx->rv.p.pre_delay,
                fx->rv.p.late_mode, fx->rv.p.late_gain, fx->rv.p.decay_time, fx->rv.p.hf_decay_ratio,
                fx->rv.p.coloration, fx->rv.p.reverb_gain, fx->rv.p.out_gain, fx->rv.p.dry_gain);
        reverb_init(&fx->rv);
    } else if (memcmp(fx->rv.raw, d, 0x40)) {  // parameters changed (status byte at 0x40 ignored)
        memcpy(fx->rv.raw, d, sizeof fx->rv.raw);
        memcpy(&fx->rv.p, d, sizeof fx->rv.p);
        reverb_update(&fx->rv);
    }
}

// VoiceInParameter comes in two sizes. Up to REV14 it is 0x170 bytes and each of its two BiquadFilterParameters is 0xC
// (enable, reserved, s16 numerator[3], denominator[2], Q14). From REV15 (SDK 20) the filters are the float form, 0x18 each
// (enable, reserved[3], f32 numerator[3], denominator[2]): the parameter is 0x188 bytes and every field after the filters
// sits 0x18 later. The client sends one parameter per voice, so the stride follows from the section size and the
// renderer's voice count (the revision word is not trusted for it). Credit: shkankin/EoWRecomp 86e9b2e61e (MIT) found it.
uint32_t audiohost__voice_stride(uint32_t voices_sz, uint32_t voices) {
    return voices && voices_sz == voices * AUDREN_VOICE_IN_FBQ ? AUDREN_VOICE_IN_FBQ : AUDREN_VOICE_IN;
}

void audiohost__update_voice(Graph *r, Voice *v, const uint8_t *p, uint8_t *out, uint32_t revision, uint32_t stride) {
    const int fbq = stride == AUDREN_VOICE_IN_FBQ, d = fbq ? AUDREN_VOICE_IN_FBQ - AUDREN_VOICE_IN : 0;
    uint8_t is_new = p[8];
    if (is_new) {
        memset(v, 0, sizeof *v);
        v->play_state = 1;
        v->mix_id = -1;
        v->splitter_id = 0xFFFFFFFF;
        for (int i = 0; i < WB_COUNT; i++) v->wb[i].sent = 1;
        v->is_new = 1;
    }
    v->in_use = 1;
    uint8_t ps = p[10];
    if (ps == 0) v->play_state = 0;
    else if (ps == 1) { if (v->play_state != 1) v->play_state = 2; }
    else if (ps == 2) v->play_state = 3;
    v->fmt = p[11];
    memcpy(&v->rate, p + 12, 4);
    uint32_t ch;
    memcpy(&ch, p + 24, 4);
    v->chans = ch > 6 ? 6 : (uint8_t)ch;
    memcpy(&v->pitch, p + 28, 4);
    memcpy(&v->volume, p + 32, 4);
    memcpy(&v->wb_count, p + 60 + d, 4);
    memcpy(&v->ds_addr, p + 72 + d, 8);
    memcpy(&v->mix_id, p + 88 + d, 4);
    memcpy(&v->splitter_id, p + 92 + d, 4);
    memcpy(v->chan_ids, p + 320 + d, 24);
    v->flush += p[345 + d];
    memcpy(&v->behaviour, p + 348 + d, 2);
    if (p[344 + d]) v->drop = 0;
    for (int f = 0; f < 2; f++) {  // the two BiquadFilterParameters: Q14 shorts (0xC) or floats (0x18), a0 a1 a2 / b1 b2
        const uint8_t *b = p + 36 + f * (fbq ? 0x18 : 0xC);
        float c[5];
        if (fbq) {
            memcpy(c, b + 4, sizeof c);
        } else {
            int16_t q[5];
            memcpy(q, b + 2, sizeof q);
            for (int k = 0; k < 5; k++) c[k] = q[k] / 16384.0f;
        }
        if (b[0] && !v->bq_on[f]) {
            v->bq_reset[f] = 1;
            if (r->log)
                LOGR(r, "[audren] v%ld biquad%d on: %.5f %.5f %.5f / %.5f %.5f%s", (long)(v - r->voice), f, c[0], c[1], c[2], c[3], c[4],
                     fbq ? " (float)" : "");
        }
        v->bq_on[f] = b[0];
        memcpy(v->bq[f], c, sizeof c);
    }
    // (the unused mix id is 0x7FFFFFFF, not a negative one: a voice routed through a splitter the renderer lacks is silent)
    if (v->mix_id == AUDIOHOST_MIX_UNUSED && v->splitter_id != AUDIOHOST_SPLITTER_NONE && !split_get(r, v->splitter_id)) {
        static int warned;
        if (!warned++)
            LOGR(r, "[audren] v%ld routes through splitter %u, beyond the renderer's %u splitters (silent)", (long)(v - r->voice),
                 v->splitter_id, r->nsplit);
    }
    ChanState *cs0 = &r->chst[v->chan_ids[0] % r->voices];
    if (is_new)
        for (int c = 0; c < v->chans; c++) memset(r->chst[v->chan_ids[c] % r->voices].valid, 0, WB_COUNT);
    for (int i = 0; i < WB_COUNT; i++) {
        const uint8_t *w = p + 96 + d + i * 0x38;
        WaveBuf *wb = &v->wb[i];
        if (!cs0->valid[i] && wb->sent) wb->addr = 0;
        if (!w[26]) {  // !SentToServer: a new buffer for the DSP
            memcpy(&wb->addr, w, 8);
            memcpy(&wb->size, w + 8, 8);
            memcpy(&wb->start, w + 16, 4);
            memcpy(&wb->end, w + 20, 4);
            wb->loop = w[24];
            wb->eos = w[25];
            memcpy(&wb->loop_count, w + 28, 4);
            memcpy(&wb->ctx, w + 32, 8);
            memcpy(&wb->loop_start, w + 48, 4);
            memcpy(&wb->loop_end, w + 52, 4);
            if ((revision >> 24) - '0' < 8) {  // WaveBuffer version 1: loop forever over [start, end)
                wb->loop_count = -1;
                wb->loop_start = wb->loop_end = 0;
            }
            wb->sent = 0;
            int vlog = r->log;
            if (vlog)
                LOGR(r, "[audren] f%llu v%ld wb%d fmt %u rate %u ch %u pitch %.3f vol %.3f mix %d res %u addr %llx size %llx "
                    "[%u,%u) loop %u/%d eos %u ctx %llx ds %llx", (unsigned long long)r->elapsed_frames,
                    (long)(v - r->voice), i, v->fmt, v->rate, v->chans, v->pitch, v->volume, v->mix_id, v->chan_ids[0],
                    (unsigned long long)wb->addr, (unsigned long long)wb->size, wb->start, wb->end, wb->loop,
                    wb->loop_count, wb->eos, (unsigned long long)wb->ctx, (unsigned long long)v->ds_addr);
            const int16_t *k = vlog && v->ds_addr ? (const int16_t *)G(r, v->ds_addr, 38, 0) : NULL;
            if (k) {
                char line[256];
                int n = snprintf(line, sizeof line, "[audren]   coefs v%ld:", (long)(v - r->voice));
                for (int j = 0; j < 19 && n > 0 && n < (int)sizeof line; j++) n += snprintf(line + n, sizeof line - n, " %d", k[j]);
                LOGR(r, "%s", line);
            }
        }
    }
    // VoiceOutStatus
    if (is_new || v->is_new) {
        memset(out, 0, 0x10);
    } else {
        memcpy(out, &cs0->played, 8);
        memcpy(out + 8, &cs0->consumed, 4);
        out[12] = v->drop;
    }
}

void audiohost__update_mix(Graph *r, const uint8_t *p, int id) {
    if (id < 0 || (uint32_t)id >= r->nmix) return;
    Mix *m = &r->mix[id];
    Mix was = *m;
    memcpy(&m->volume, p, 4);
    memcpy(&m->bufs, p + 8, 4);
    if (m->bufs > MIXBUF_MAX) m->bufs = MIXBUF_MAX;
    m->used = p[12];
    memcpy(&m->dest, p + 0x924, 4);
    memcpy(&m->dest_splitter, p + 0x928, 4);
    memcpy(m->vol, p + 0x24, sizeof m->vol);
    if (!m->buf) m->buf = calloc(MIXBUF_MAX * r->sample_count, sizeof(float));
    // (logged when it changes: some games send every mix with every update)
    if (was.buf && was.volume == m->volume && was.bufs == m->bufs && was.used == m->used && was.dest == m->dest &&
        !memcmp(was.vol, m->vol, sizeof m->vol))
        return;
    char line[1024];
    int n = snprintf(line, sizeof line, "[audren] mix %d used %u vol %.3f bufs %u dest %d:", id, m->used, m->volume, m->bufs, m->dest);
    for (int i = 0; i < MIXBUF_MAX * MIXBUF_MAX && n > 0 && n < (int)sizeof line; i++)
        if (m->vol[i] != 0) n += snprintf(line + n, sizeof line - n, " %d>%d=%.3f", i / MIXBUF_MAX, i % MIXBUF_MAX, m->vol[i]);
    LOGR(r, "%s", line);
}

// The splitter section (Ryujinx SplitterContext.Update, MIT): a 0x20 header (SNDH, state count, destination count), the
// states (SNDI, id, sample rate, destination count, the destination ids, 12 more bytes), then the destinations (SNDD,
// id, 24 buffer volumes, mix id, [REV12+: two biquads], used, reset previous volume): 0x70 bytes each, 0x90 from REV12.
// A state's list is relinked whole on each update. Before REV5 a state takes at most destinations / states of its ids
// (the SDK's old bug, kept by the real renderer). From REV13 the client says when the previous volumes reset; before,
// they reset when a destination becomes used. Returns the bytes read (0: no section).
uint32_t audiohost__update_splitters(Graph *r, const uint8_t *p, const uint8_t *end, uint32_t revision) {
    const uint32_t rv = (revision >> 24) - '0';
    if (!r->nsplit || p + 0x20 > end) return 0;
    uint32_t magic, ns, nd;
    memcpy(&magic, p, 4), memcpy(&ns, p + 4, 4), memcpy(&nd, p + 8, 4);
    if (magic != 0x48444E53) return 0;   // "SNDH"
    const uint8_t *q = p + 0x20;
    for (uint32_t i = 0; i < ns && q + 16 <= end; i++) {
        int32_t id, count;
        uint32_t sr;
        memcpy(&magic, q, 4), memcpy(&id, q + 4, 4), memcpy(&sr, q + 8, 4), memcpy(&count, q + 12, 4);
        if (magic != 0x49444E53 || count < 0 || (uint64_t)(end - q) < 16 + 4ull * (uint32_t)count + 12) break;   // "SNDI"
        const uint8_t *ids = q + 16;
        q += 16 + 4 * (uint32_t)count + 12;
        if (id < 0 || (uint32_t)id >= r->nsplit) continue;
        Splitter *sp = &r->split[id];
        for (int32_t di = sp->head, k = 0; di >= 0 && (uint32_t)k < r->nsdest; k++) {   // unlink the old list
            int32_t nx = r->sdest[di].next;
            r->sdest[di].next = -1;
            di = nx;
        }
        sp->head = -1, sp->count = 0, sp->sample_rate = sr;
        uint32_t n = (uint32_t)count;
        if (rv < 5 && n > r->nsdest / r->nsplit) n = r->nsdest / r->nsplit;
        int32_t prev = -1;
        for (uint32_t k = 0; k < n; k++) {
            int32_t di;
            memcpy(&di, ids + 4 * k, 4);
            if (di < 0 || (uint32_t)di >= r->nsdest || di == prev) break;
            if (prev < 0) sp->head = di;
            else r->sdest[prev].next = di;
            r->sdest[di].next = -1;
            prev = di;
            sp->count++;
        }
    }
    const uint32_t stride = rv >= 12 ? 0x90 : 0x70, used_at = rv >= 12 ? 0x84 : 0x6C;
    for (uint32_t i = 0; i < nd && q + stride <= end; i++, q += stride) {
        int32_t id, mix;
        memcpy(&magic, q, 4), memcpy(&id, q + 4, 4), memcpy(&mix, q + 0x68, 4);
        if (magic != 0x44444E53) break;   // "SNDD"
        if (id < 0 || (uint32_t)id >= r->nsdest) continue;
        SplitDest *d = &r->sdest[id];
        uint8_t used = q[used_at], reset = rv >= 13 ? q[used_at + 1] : (uint8_t)(!d->used && used);
        int changed = d->mix_id != mix || d->used != used || memcmp(d->vol, q + 8, sizeof d->vol);
        d->mix_id = mix;
        memcpy(d->vol, q + 8, sizeof d->vol);
        if (reset) memcpy(d->prev, d->vol, sizeof d->prev), d->need_update = 0;
        d->used = used;
        uint8_t bq = rv >= 12 && (q[0x6C] || q[0x6C + 12]);
        if (bq && !d->bq_on) {
            static int warned;
            if (!warned++) LOGR(r, "[audren] splitter destination biquads not implemented (destination %d plays unfiltered)", id);
        }
        d->bq_on = bq;
        if (changed && r->log) {
            char line[512];
            int n = snprintf(line, sizeof line, "[audren] f%llu splitter destination %d used %u mix %d:", (unsigned long long)r->elapsed_frames,
                             id, used, mix);
            for (int b = 0; b < MIXBUF_MAX && n > 0 && n < (int)sizeof line; b++)
                if (d->vol[b] != 0) n += snprintf(line + n, sizeof line - n, " %d=%.3f", b, d->vol[b]);
            LOGR(r, "%s", line);
        }
    }
    return (uint32_t)(q - p);
}
