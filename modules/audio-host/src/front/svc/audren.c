// src/front/svc/audren.c: audren:u, IAudioRenderer and IAudioDevice: the request words, RequestUpdate's sections
// in and out, OpenAudioRenderer (moved from the service library, AH2; CONTRACTS section 4). SPDX-License-Identifier: MIT
//
// Modelled on Ryujinx's AudioRenderer (MIT: VoiceState / StateUpdater): the guest's update sections are parsed into
// the core graph (audren_wire.c), the core renders, the session (../session.c) paces and outputs.
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include "../front_internal.h"

// RequestUpdate: input is an UpdateDataHeader + sections; write a matching output.
static void request_update(Renderer *r, const AudiohostReq *req, AudiohostResp *resp) {
    const AudiohostBuf *in = req_in_buf(req, 0), *out = req_out_buf(req, 0);
    if (!in || !out || !in->size || !out->size) return;
    const uint8_t *ip = (const uint8_t *)G(&r->g, in->addr, in->size, 0);
    uint8_t *op = (uint8_t *)G(&r->g, out->addr, out->size, 1);
    if (!ip || !op || in->size < 0x40 || out->size < 0x40) return;
    const uint32_t *h = (const uint32_t *)ip;
    uint32_t behavior_sz = h[1], pools_sz = h[2], voices_sz = h[3], chans_sz = h[4], effects_sz = h[5];
    uint32_t mixes_sz = h[6], sinks_sz = h[7], perf_sz = h[8];
    const uint32_t vstride = audiohost__voice_stride(voices_sz, r->voices_open);   // (0x170, or 0x188 from REV15)
    uint32_t npools = pools_sz / 0x20, nvoices = voices_sz / vstride, neffects = effects_sz / 0xC0;
    uint32_t nchans = chans_sz / 0x70, nsinks = sinks_sz / 0x140;
    if (nvoices > r->g.voices) nvoices = r->g.voices;
    if (nchans > r->g.voices) nchans = r->g.voices;
    memset(op, 0, out->size);
    uint32_t *oh = (uint32_t *)op;
    oh[0] = h[0];
    uint32_t o = 0x40;
    pthread_mutex_lock(&r->lock);
    // memory pools: acknowledge attach/detach requests
    const uint8_t *pin = ip + 0x40 + behavior_sz;
    oh[2] = npools * 0x10;
    for (uint32_t i = 0; i < npools && o + 0x10 <= out->size; i++, o += 0x10) {
        uint32_t st = *(const uint32_t *)(pin + i * 0x20 + 0x10);
        *(uint32_t *)(op + o) = st == 4 ? 5 : st == 2 ? 3 : st;
    }
    // voice channel resources
    const uint8_t *cin = pin + pools_sz;
    for (uint32_t i = 0; i < nchans; i++) {
        const uint8_t *c = cin + i * 0x70;
        uint32_t id;
        memcpy(&id, c, 4);
        if (id >= r->g.voices) continue;
        r->g.chres[id].used = c[0x64];
        if (c[0x64]) memcpy(r->g.chres[id].mix, c + 4, sizeof r->g.chres[id].mix);
    }
    // voices
    const uint8_t *vin = cin + chans_sz;
    if (nvoices && vstride != r->voice_stride) {
        r->voice_stride = vstride;
        LOGI(r, "[audren] voice parameters: 0x%x bytes each (%s biquads), section 0x%x for %u voices", vstride,
             vstride == AUDREN_VOICE_IN_FBQ ? "float" : "Q14", voices_sz, r->voices_open);
    }
    oh[3] = r->g.voices * 0x10;
    for (uint32_t i = 0; i < r->g.voices; i++) r->g.voice[i].in_use = 0;
    for (uint32_t i = 0; i < nvoices && o + 0x10 <= out->size; i++, o += 0x10) {
        const uint8_t *v = vin + i * vstride;
        if (v[9]) audiohost__update_voice(&r->g, &r->g.voice[i], v, op + o, r->revision, vstride);
    }
    // effects: report them as enabled/disabled per request (aux, delay and reverb run in apply_effects).
    // REV9+ clients use EffectInfoVersion2, whose OutStatus is 0x90 bytes (state + reserved + 0x80 result state);
    // sdk EffectManager::UpdateEffectOutStatus strides 0x90. With 0x10 the client read every effect after slot 0
    // from the wrong place and IsXxxRemovable never became true (one game's first course load stalled on it).
    const uint8_t *ein = vin + voices_sz;
    const uint32_t estride = (r->revision >> 24) - '0' >= 9 ? 0x90 : 0x10;
    oh[5] = neffects * estride;
    for (uint32_t i = 0; i < neffects && o + estride <= out->size; i++, o += estride) {
        const uint8_t *e = ein + i * 0xC0;
        op[o] = e[2] ? 3 : 4;  // EffectState Enabled / Disabled
        if (i < r->g.effects) audiohost__effect_update(&r->g, &r->g.fx[i], e);
        static uint32_t seen_types;
        if (e[0] && e[0] < 32 && !(seen_types & (1u << e[0]))) {
            seen_types |= 1u << e[0];
            LOGI(r, "[audren] effect type %u used%s: slot %u mix %d enabled %u", e[0], e[0] >= 2 && e[0] <= 4 ? "" : " (not implemented)", i,
                *(const int32_t *)(e + 4), e[2]);
        }
        if (e[0] && r->g.log) {
            static uint8_t last[16][0xC0];
            if (i < 16 && memcmp(last[i], e, 0xC0)) {
                memcpy(last[i], e, 0xC0);
                char line[512];
                int n = snprintf(line, sizeof line, "[audren] f%llu effect %u:", (unsigned long long)r->g.elapsed_frames, i);
                for (int k = 0; k < 0x70 && n > 0 && n < (int)sizeof line; k += 4) n += snprintf(line + n, sizeof line - n, " %08x", *(const uint32_t *)(e + k));
                LOGI(r, "%s", line);
            }
        }
    }
    // mixes: the section ends right before the sinks
    const uint8_t *sin = ip + h[15] - perf_sz - sinks_sz;
    const uint8_t *min = sin - mixes_sz;
    // splitters: between the effects and the mixes (the header has no size for them)
    const uint8_t *spin = ein + effects_sz;
    if (r->g.nsplit && spin < min && spin >= ip && min <= ip + in->size) {
        uint32_t n = audiohost__update_splitters(&r->g, spin, min, r->revision);
        if (n && !r->split_logged) {
            r->split_logged = 1;
            LOGI(r, "[audren] splitters: %u states, %u destinations (destination stride 0x%x)", r->g.nsplit, r->g.nsdest,
                 (r->revision >> 24) - '0' >= 12 ? 0x90u : 0x70u);
        }
    }
    if ((r->revision >> 24) - '0' >= 7 && *(const uint32_t *)min == 0xCAFEBABE) {
        uint32_t n = *(const uint32_t *)(min + 4);
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *m = min + 0x20 + i * 0x930;
            int32_t id;
            memcpy(&id, m + 16, 4);
            audiohost__update_mix(&r->g, m, id);
        }
    } else {
        for (uint32_t i = 0; i < mixes_sz / 0x930; i++) audiohost__update_mix(&r->g, min + i * 0x930, i);
    }
    // sinks
    oh[7] = nsinks * 0x20;
    for (uint32_t i = 0; i < nsinks; i++, o += 0x20) {
        const uint8_t *s = sin + i * 0x140;
        if (s[0] == 1) {  // device sink
            r->g.sink_used = s[1];
            uint32_t n;
            memcpy(&n, s + 0x20 + 0x100, 4);
            r->g.sink_inputs = n > 6 ? 6 : n;
            memcpy(r->g.sink_input, s + 0x124, 6);
        }
    }
    uint64_t elapsed = r->g.elapsed_frames;
    pthread_mutex_unlock(&r->lock);
    oh[8] = perf_sz ? 0x10 : 0;
    o += oh[8];
    oh[1] = 0xB0;  // behavior / error info
    o += 0xB0;
    if ((r->revision >> 24) - '0' >= 5) {  // render info: elapsed frame count (REV5+; one game's REV4 has none and
        oh[10] = 0x10;                     // checks the total size)
        if (o + 0x10 <= out->size) *(uint64_t *)(op + o) = elapsed;
        o += 0x10;
    }
    oh[15] = o;
    (void)resp;
    if (r->lockstep) audiohost__renderer_frame(r);
}

static void renderer_request(Renderer *r, const AudiohostReq *req, AudiohostResp *resp) {
    switch (req->cmd) {
    case 0: OUTW(uint32_t, 0) = r->g.sample_rate; resp_size(resp, 4); break;
    case 1: OUTW(uint32_t, 0) = r->g.sample_count; resp_size(resp, 4); break;
    case 2: OUTW(uint32_t, 0) = r->mix_buffers; resp_size(resp, 4); break;
    case 3: OUTW(uint32_t, 0) = r->state; resp_size(resp, 4); break;
    case 4: case 10: request_update(r, req, resp); break;
    case 5: r->state = 0; break;
    case 6: r->state = 1; break;
    case 7: resp_copy(resp, r->event_r); break;
    case 8: break;
    case 9: OUTW(uint32_t, 0) = 100; resp_size(resp, 4); break;
    default: LOGI(r, "[audren] IAudioRenderer cmd %u (ok)", req->cmd);
    }
}

static void audio_device_request(AudiohostInstance *inst, const AudiohostReq *req, AudiohostResp *resp) {
    switch (req->cmd) {
    case 0: case 6: {  // ListAudioDeviceName(Auto)
        const AudiohostBuf *b = req_out_buf(req, 0);
        char *p = b && b->size >= 0x100 ? (char *)GI(inst, b->addr, 0x100, 1) : NULL;
        if (p) strcpy(p, "AudioTvOutput");
        OUTW(uint32_t, 0) = 1;
        resp_size(resp, 4);
        break;
    }
    case 3: case 10: {  // GetActiveAudioDeviceName(Auto)
        const AudiohostBuf *b = req_out_buf(req, 0);
        char *p = b && b->size ? (char *)GI(inst, b->addr, b->size, 1) : NULL;
        if (p) strncpy(p, "AudioTvOutput", b->size);
        break;
    }
    case 4: case 11: case 12: {   // the device events (never signalled: the device never changes for the guest)
        uint32_t h;
        event_new(inst, &h);
        resp_copy(resp, h);
        break;
    }
    case 5: OUTW(uint32_t, 0) = 2; resp_size(resp, 4); break;  // GetActiveChannelCount
    case 8: OUTW(float, 0) = 1.0f; resp_size(resp, 4); break;
    default: break;
    }
}

static void open_renderer(AudiohostInstance *inst, const AudiohostReq *req, AudiohostResp *resp) {
    // OpenAudioRenderer(params, work size, aruid, pid, transfer mem, process)
    if (!req->data || req->data_size < 0x34) { audiohost__log(inst, AUDIOHOST_LOG_WARN, "[audren] OpenAudioRenderer: short parameters"); return; }
    Renderer *r = (Renderer *)calloc(1, sizeof *r);
    if (!r) return;
    const uint32_t *p = (const uint32_t *)req->data;
    // The guest sets the frame length here and the render buffers hold AUDIOHOST_BLOCK_MAX samples. Ryujinx's AudioRenderSystem
    // (MIT, Ryujinx.Audio/Renderer/Server/AudioRenderSystem.cs) does not check it; real titles use 160 or 240. A larger value
    // is refused with a module 153 result (ResultCode.OperationFailed, Ryujinx.Audio/ResultCode.cs) rather than clamped,
    // because a clamp would change the frame period the guest paces itself by.
    if (p[1] > AUDIOHOST_BLOCK_MAX) {
        audiohost__log(inst, AUDIOHOST_LOG_WARN, "[audren] OpenAudioRenderer: sample count %u above %u refused", p[1], AUDIOHOST_BLOCK_MAX);
        resp->result = AUDREN_R_OPERATION_FAILED;
        free(r);
        return;
    }
    r->inst = inst;
    r->g.sample_rate = p[0]; r->g.sample_count = p[1]; r->mix_buffers = p[2]; r->submixes = p[3];
    r->g.voices = r->voices_open = p[4]; r->sinks = p[5]; r->g.effects = p[6]; r->perf_frames = p[7];
    r->splitters = p[9];
    r->revision = p[12];
    // splitters (REV2+): states and destinations, both or none (bounded: the tables are taken here, at open)
    if ((r->revision >> 24) - '0' >= 2) r->g.nsplit = p[9] > 1024 ? 1024 : p[9], r->g.nsdest = p[10] > 8192 ? 8192 : p[10];
    r->state = 1;
    if (!r->g.sample_rate) r->g.sample_rate = 48000;
    if (!r->g.sample_count) r->g.sample_count = 240;
    if (r->g.voices > 1024) r->g.voices = 1024;
    if (r->g.effects > 256) r->g.effects = 256;
    r->g.nmix = r->submixes + 1;
    if (r->g.nmix > 256) r->g.nmix = 256;
    pthread_mutex_init(&r->lock, NULL);
    graph_alloc(&r->g);
    audiohost__renderer_bind(r);
    r->g.log = flag(audiohost__setting(inst, "NXGLUE_DEBUG_LOG:audio_log"));
    r->g.no_aux = flag(audiohost__setting(inst, "NXGLUE_DEBUG_TEST:no_aux"));
    r->g.no_delay = flag(audiohost__setting(inst, "NXGLUE_DEBUG_TEST:no_delay"));
    r->g.reverb_toggle = (uint32_t)num(audiohost__setting(inst, "NXGLUE_DEBUG_TEST:reverb_toggle"), 0);
    r->g.solo = (int)num(audiohost__setting(inst, "NXGLUE_DEBUG_TEST:audio_solo"), -1);
    r->lockstep = flag(audiohost__setting(inst, "NXGLUE_DEBUG_TEST:audio_lockstep"));
    r->hash_log = flag(audiohost__setting(inst, "NXGLUE_DEBUG_LOG:audio_hash"));
    r->rt = inst->rt && !r->lockstep;   // (lockstep: the timer only signals; no device deadline to keep)
    r->hash = AUDIOHOST_OUT_FNV_SEED;
    AudiohostOut *k = inst->sink;
    // NXGLUE_AUDIO_SURROUND (owner 3dnw-props-1201): off (default) = stereo, the six channels downmixed as before;
    // 5.1 / 7.1 = the game's final mix on that many output channels (the OS / the back end converts if the device has fewer)
    const char *sur = audiohost__setting(inst, "NXGLUE_AUDIO_SURROUND");
    r->out_ch = sur && (!strcmp(sur, "5.1") || !strcmp(sur, "6")) ? 6 : sur && (!strcmp(sur, "7.1") || !strcmp(sur, "8")) ? 8 : 2;
    r->g.out_ch = (int)r->out_ch;
    if (r->out_ch != 2) LOGI(r, "[audren] surround output: %u channels", r->out_ch);
    r->stream = k->open(k->ctx, "audren", r->g.sample_rate, r->out_ch);
    r->event_id = event_new(inst, &r->event_r);
    if (!audiohost__track(inst, r, NULL)) { LOGI(r, "[audren] too many renderers (%d)", AUDIOHOST_AUD_MAX); audiohost__renderer_free(r); return; }
    uint64_t period = (uint64_t)r->g.sample_count * 1000000000ull / r->g.sample_rate;   // (session.c renderer_period)
    r->timer = inst->clock->timer_start(inst->clock->ctx, "audren", period, audiohost__renderer_tick, r);
    LOGI(r, "[audren] renderer REV%d: %u Hz, %u samples/frame, %u voices, %u mixes, %u mix buffers, %u splitters (%u destinations), %u effects%s%s",
         (int)(r->revision >> 24) - '0', r->g.sample_rate, r->g.sample_count, r->g.voices, r->g.nmix, r->mix_buffers, r->splitters, r->g.nsdest,
         r->g.effects, r->stream ? "" : " (no output stream: real-time pacing)", r->lockstep ? " (lockstep)" : "");
    resp_object(inst, resp, AUDIOHOST_OBJ_RENDERER, r);
}

static void audren_u_request(AudiohostInstance *inst, const AudiohostReq *req, AudiohostResp *resp) {
    switch (req->cmd) {
    case 0: open_renderer(inst, req, resp); break;
    // GetWorkBufferSize: the DSP's work memory, which this renderer never touches (its state is the host's). It comes
    // out of the game's audio heap: one game's is 20 MB, and the 16 MB asked here before left too little for its sound
    // archives. 2 MB (the default) is about what the real service asks for such a renderer; a port whose game wants
    // another size names it in AudiohostConfig.work_buffer (design appendix B: 64 KB vs 2 MB).
    case 1: OUTW(uint64_t, 0) = inst->work_buffer; resp_size(resp, 8); break;
    case 2: case 4: resp_object(inst, resp, AUDIOHOST_OBJ_AUDIO_DEV, NULL); break;
    default: audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audren] cmd %u (ok)", req->cmd);
    }
}

int audiohost__audren_request(AudiohostInstance *inst, AudiohostObject *o, const AudiohostReq *req, AudiohostResp *resp) {
    switch (o->kind) {
    case AUDIOHOST_OBJ_AUDREN_U: audren_u_request(inst, req, resp); break;
    case AUDIOHOST_OBJ_RENDERER: renderer_request((Renderer *)o->p, req, resp); break;
    case AUDIOHOST_OBJ_AUDIO_DEV: audio_device_request(inst, req, resp); break;
    default: return AUDIOHOST_E_NOT_FOUND;
    }
    return AUDIOHOST_OK;
}
