// src/core/render.c: one block: voices (decode, 4-point Hermite resampling, two biquads, ramped gains; to a mix or through a splitter), submixes deepest first, the final mix and its sink, downmixed to stereo (moved, AH2). SPDX-License-Identifier: MIT
#include "core_internal.h"

// One channel into a mix: per-buffer gains ramped from the previous block's to this block's (a channel resource's or a
// splitter destination's volumes, times the voice volume).
static inline void mix_ramp(Mix *dst, const float *smp, uint32_t N, float pv, const float *prev, float cv, const float *cur) {
    for (uint32_t b = 0; b < dst->bufs && b < MIXBUF_MAX; b++) {
        float g0 = pv * prev[b], g1 = cv * cur[b];
        if (g0 == 0 && g1 == 0) continue;
        float *o = dst->buf + b * N, dg = (g1 - g0) / N;
        for (uint32_t i = 0; i < N; i++) o[i] += smp[i] * (g0 + dg * i);
    }
}

// A splitter destination that plays: used, and its mix is one of ours (Ryujinx SplitterDestination.IsConfigured + the
// mix count check of CommandGenerator).
static inline Mix *dest_mix(Graph *r, const SplitDest *d) {
    return d->used && d->mix_id != AUDIOHOST_MIX_UNUSED ? find_mix(r, d->mix_id) : NULL;
}

// The splitter a voice or sub mix plays through: its mix id unused and its splitter id in range.
static inline Splitter *route_split(Graph *r, int32_t mix_id, uint32_t splitter_id) {
    return mix_id == AUDIOHOST_MIX_UNUSED && splitter_id != AUDIOHOST_SPLITTER_NONE ? split_get(r, splitter_id) : NULL;
}

// The sub mixes' order (deepest first): a mix's depth is 1 + its deepest destination's (the final mix 0), at most 64.
// Relaxed to the fixed point, so a plain chain gets its length (the walk this replaced) and a splitter fan-out the
// longest of its paths.
static void mix_depths(Graph *r, int *depth, uint32_t nm) {
    for (int round = 0; round <= 64; round++) {
        int changed = 0;
        for (uint32_t m = 1; m < nm; m++) {
            Mix *x = &r->mix[m];
            if (!x->used) continue;
            int best = 0;
            Mix *t = find_mix(r, x->dest);
            Splitter *sp = t ? NULL : route_split(r, x->dest, x->dest_splitter);
            if (t) best = depth[t - r->mix];
            else if (sp)
                for (int32_t di = sp->head, k = 0; di >= 0 && (uint32_t)k < r->nsdest; di = r->sdest[di].next, k++) {
                    Mix *y = dest_mix(r, &r->sdest[di]);
                    if (y && depth[y - r->mix] > best) best = depth[y - r->mix];
                }
            int d = best + 1 > 64 ? 64 : best + 1;
            if (d != depth[m]) depth[m] = d, changed = 1;
        }
        if (!changed) break;
    }
}

void render_frame(Graph *r, float *stereo) {
    uint32_t N = r->sample_count > AUDIOHOST_BLOCK_MAX ? AUDIOHOST_BLOCK_MAX : r->sample_count;   // (open refuses more: a bound for the stack buffers)
    for (uint32_t m = 0; m < r->nmix; m++)
        if (r->mix[m].buf) memset(r->mix[m].buf, 0, sizeof(float) * MIXBUF_MAX * N);
    int16_t tmp[HIST + 4096];
    float smp[4096];
    for (uint32_t vi = 0; vi < r->voices; vi++) {
        Voice *v = &r->voice[vi];
        if (!v->in_use) continue;
        int play = voice_prepare(r, v);
        if (!play || v->wb_count == 0 || v->drop) continue;
        Mix *dst = find_mix(r, v->mix_id);
        Splitter *sp = dst ? NULL : route_split(r, v->mix_id, v->splitter_id);
        float ratio = (float)v->rate / r->sample_rate * v->pitch;
        if (!(ratio > 0) || ratio > 8) ratio = 1;
        int nch = v->chans > 6 ? 6 : v->chans;
        for (int c = 0; c < nch; c++) {
            uint32_t rid = v->chan_ids[c] % r->voices;
            ChanState *cs = &r->chst[rid];
            ChanRes *cr = &r->chres[rid];
            int need = (int)(cs->fraction + ratio * N);
            if (need > 4096) need = 4096;
            memcpy(tmp, cs->hist, sizeof cs->hist);
            int got = decode_voice(r, v, c, cs, tmp + HIST, need);
            if (got < need) memset(tmp + HIST + got, 0, (need - got) * 2);
            float pos = cs->fraction;
            for (uint32_t i = 0; i < N; i++, pos += ratio) {
                int k = (int)pos;
                float f = pos - k;
                if (k + 3 > need + HIST - 1) k = need + HIST - 4;
                float y0 = tmp[k], y1 = tmp[k + 1], y2 = tmp[k + 2], y3 = tmp[k + 3];
                if (ratio == 1.0f && f == 0) { smp[i] = y1; continue; }
                // 4-point Hermite between y1 and y2
                float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2 * y2 - 0.5f * y3;
                float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
                smp[i] = ((c3 * f + c2) * f + c1) * f + y1;
            }
            for (int fi = 0; fi < 2; fi++) {
                if (!v->bq_on[fi]) continue;
                float *st = cs->bq[fi], *k = v->bq[fi];
                if (v->bq_reset[fi]) st[0] = st[1] = 0;
                for (uint32_t i = 0; i < N; i++) {
                    float in = smp[i], o = in * k[0] + st[0];
                    st[0] = in * k[1] + o * k[3] + st[1];
                    st[1] = in * k[2] + o * k[4];
                    smp[i] = o;
                }
            }
            cs->fraction = cs->fraction + ratio * N - need;
            if (cs->fraction < 0 || cs->fraction >= 1) cs->fraction = 0;
            memcpy(cs->hist, tmp + need, sizeof cs->hist);
            if (!dst && !sp) continue;
            if (r->solo >= 0 && (int)vi != r->solo) continue;
            if (dst) { mix_ramp(dst, smp, N, v->prev_volume, cr->prev, v->volume, cr->mix); continue; }
            // through the splitter: this channel's destinations are c, c + nch, c + 2 nch ... of its list
            for (int32_t di = sp->head, k = 0; di >= 0 && (uint32_t)k < r->nsdest; di = r->sdest[di].next, k++) {
                if (k % nch != c) continue;
                SplitDest *d = &r->sdest[di];
                Mix *t = dest_mix(r, d);
                if (!t) continue;
                mix_ramp(t, smp, N, v->prev_volume, d->prev, v->volume, d->vol);
                d->need_update = 1;
            }
        }
        for (int c = 0; c < nch; c++) {
            ChanRes *cr = &r->chres[v->chan_ids[c] % r->voices];
            memcpy(cr->prev, cr->mix, sizeof cr->prev);
        }
        v->bq_reset[0] = v->bq_reset[1] = 0;
        v->prev_volume = v->volume;
    }
    // the splitter destinations played this block keep their volumes as the next block's previous ones
    // (Ryujinx SplitterContext.UpdateInternalState, after the voices)
    for (uint32_t i = 0; i < r->nsdest; i++) {
        SplitDest *d = &r->sdest[i];
        if (d->used && d->need_update) memcpy(d->prev, d->vol, sizeof d->prev);
        d->need_update = 0;
    }
    // sub mixes, deepest first
    int depth[256] = {0};
    uint32_t nm = r->nmix < 256 ? r->nmix : 256;
    mix_depths(r, depth, nm);
    int maxd = 0;
    for (uint32_t m = 1; m < nm; m++)   // (every sub mix the renderer accepts, 256 at most: review F8, 11-21; was < 64)
        if (r->mix[m].used && depth[m] > maxd) maxd = depth[m];
    for (int d = maxd; d >= 1; d--) {
        for (uint32_t m = 1; m < nm; m++) {
            Mix *s = &r->mix[m];
            if (!s->used || depth[m] != d) continue;
            apply_effects(r, (int32_t)m, s);
            Mix *t = find_mix(r, s->dest);
            Splitter *sp = t ? NULL : route_split(r, s->dest, s->dest_splitter);
            if (sp && s->bufs) {   // the k-th destination takes buffer k % bufs, no ramp (Ryujinx GenerateMix)
                for (int32_t di = sp->head, k = 0; di >= 0 && (uint32_t)k < r->nsdest; di = r->sdest[di].next, k++) {
                    const SplitDest *dd = &r->sdest[di];
                    Mix *u = dest_mix(r, dd);
                    if (!u || u == s) continue;
                    float *src = s->buf + ((uint32_t)k % s->bufs) * N;
                    for (uint32_t j = 0; j < u->bufs; j++) {
                        float g = s->volume * dd->vol[j];
                        if (g == 0) continue;
                        float *o = u->buf + j * N;
                        for (uint32_t q = 0; q < N; q++) o[q] += src[q] * g;
                    }
                }
                continue;
            }
            if (!t || t == s) continue;
            for (uint32_t i = 0; i < s->bufs; i++)
                for (uint32_t j = 0; j < t->bufs; j++) {
                    float g = s->volume * s->vol[i * MIXBUF_MAX + j];
                    if (g == 0) continue;
                    float *src = s->buf + i * N, *o = t->buf + j * N;
                    for (uint32_t k = 0; k < N; k++) o[k] += src[k] * g;
                }
        }
    }
    // final mix -> device sink (FL FR FC LFE BL BR) -> stereo, or (NXGLUE_AUDIO_SURROUND) the six channels as they
    // are: 5.1 in the sink's order (FL FR FC LFE BL BR); 7.1 (FL FR FC LFE BL BR SL SR) gives the game's two surround channels
    // to both the back and the side pairs at -3 dB. A stereo sink leaves FC / LFE / surround silent.
    Mix *f = find_mix(r, 0);
    if (f) apply_effects(r, 0, f);
    if (r->out_ch == 6 || r->out_ch == 8) {
        const uint32_t oc = (uint32_t)r->out_ch;
        for (uint32_t i = 0; i < N; i++) {
            float ch[6] = {0};
            if (f && r->sink_used)
                for (int c = 0; c < r->sink_inputs && c < 6; c++)
                    if (r->sink_input[c] < f->bufs) ch[c] = f->buf[r->sink_input[c] * N + i] * f->volume;
            float *o = stereo + (size_t)i * oc;
            for (int c = 0; c < 4; c++) o[c] = clampf(ch[c] / 32768.f, -1, 1);
            float g = oc == 8 ? 0.707f : 1.0f;
            o[4] = clampf(g * ch[4] / 32768.f, -1, 1), o[5] = clampf(g * ch[5] / 32768.f, -1, 1);
            if (oc == 8) o[6] = o[4], o[7] = o[5];
        }
        return;
    }
    for (uint32_t i = 0; i < N; i++) {
        float ch[6] = {0};
        if (f && r->sink_used)
            for (int c = 0; c < r->sink_inputs && c < 6; c++)
                if (r->sink_input[c] < f->bufs) ch[c] = f->buf[r->sink_input[c] * N + i] * f->volume;
        float L = ch[0], R = ch[1];
        if (r->sink_inputs >= 6) {
            L += 0.707f * ch[2] + 0.251f * ch[3] + 0.707f * ch[4];
            R += 0.707f * ch[2] + 0.251f * ch[3] + 0.707f * ch[5];
        }
        stereo[i * 2] = clampf(L / 32768.f, -1, 1);
        stereo[i * 2 + 1] = clampf(R / 32768.f, -1, 1);
    }
}
