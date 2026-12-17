// src/front/aux_ring.c: the aux effect's send and return rings in guest memory (the core's insert callback; moved, AH2). SPDX-License-Identifier: MIT
#include <math.h>
#include "front_internal.h"

// An aux effect as the DSP runs it (Ryujinx AuxiliaryBufferCommand): per channel the frame's samples (int32, the
// mix buffers' 16-bit scale) go to the send ring at its DSP write offset + channel * N, and the processed ones come
// back from the return ring at its DSP read offset + channel * N; then both offsets move on by channels * N.
// NXGLUE_DEBUG_TEST=no_aux=1: passed through instead (as before).
void audiohost__aux_process(Graph *r, Effect *fx, Mix *m, uint32_t N) {
    uint32_t cnt = fx->aux_count, ch = fx->aux_ch;
    uint64_t bytes = 0x80 + (uint64_t)cnt * 4;
    uint8_t *sb = !r->no_aux && fx->enabled && cnt && ch ? (uint8_t *)G(r, fx->aux_send, bytes, 1) : NULL;
    uint8_t *rb = sb ? (uint8_t *)G(r, fx->aux_ret, bytes, 1) : NULL;
    bool ok = sb && rb;
    uint32_t *sinfo = ok ? (uint32_t *)(sb + 0x40) : NULL, *rinfo = ok ? (uint32_t *)(rb + 0x40) : NULL;
    int32_t *sdata = ok ? (int32_t *)(sb + 0x80) : NULL, *rdata = ok ? (int32_t *)(rb + 0x80) : NULL;
    uint32_t w0 = ok ? sinfo[1] % cnt : 0, r0 = ok ? rinfo[0] % cnt : 0;
    for (uint32_t c = 0; c < ch && c < 24; c++) {
        if (fx->aux_in[c] >= m->bufs || fx->aux_out[c] >= m->bufs) continue;
        float *in = m->buf + (fx->aux_in[c] % MIXBUF_MAX) * N, *out = m->buf + (fx->aux_out[c] % MIXBUF_MAX) * N;
        if (!ok) {
            if (in != out) memcpy(out, in, N * sizeof(float));
            continue;
        }
        uint32_t w = (w0 + c * N) % cnt, rd = (r0 + c * N) % cnt;
        for (uint32_t s = 0; s < N; s++) {
            r->aux_si += (double)in[s] * in[s];
            sdata[w] = (int32_t)in[s];
            if (++w == cnt) w = 0;
        }
        for (uint32_t s = 0; s < N; s++) {
            out[s] = (float)rdata[rd];
            r->aux_so += (double)out[s] * out[s];
            if (++rd == cnt) rd = 0;
        }
    }
    if (ok) {
        sinfo[1] = (uint32_t)((w0 + (uint64_t)ch * N) % cnt);
        rinfo[0] = (uint32_t)((r0 + (uint64_t)ch * N) % cnt);
        if (r->log && ++r->aux_n % 50 == 0) {  // (levels sent and returned over 50 frames, both sides' offsets: CPU @0, DSP @0x40)
            const uint32_t *scpu = (const uint32_t *)sb, *rcpu = (const uint32_t *)rb;
            LOGR(r, "[audren] aux: ch %u ring %u, sent rms %.1f returned rms %.1f; send cpu r/w %u/%u dsp r/w %u/%u; return cpu "
                "r/w %u/%u dsp r/w %u/%u", ch, cnt, sqrt(r->aux_si / (50.0 * ch * N)), sqrt(r->aux_so / (50.0 * ch * N)), scpu[0],
                scpu[1], sinfo[0], sinfo[1], rcpu[0], rcpu[1], rinfo[0], rinfo[1]);
            r->aux_si = r->aux_so = 0;
        }
    }
}
