// audio-host on core/rt (AH3): the one audio-host instance of the process, its AudiohostHost on the
// kernel (guest memory, the bridge's event table, host thread names, the host log). sys-host does not make one then:
// nxrt_bridge_hos_init hands this instance to it (SyshostConfig.audio) and sys-host forwards the audio services here
// (calls one way: sys-host -> audio-host; audio-host never names sys-host). The output is the embedder's
// (AudiohostOut of the library output, audiohost_out.h; NULL = silent), or, with the audio-port config
// (NxrtAudioBridgeConfig.backend, additive by size), the library output made here on the port's back end: the saved
// Audio output choice, the menu Volume and the reverb switch come from the port's getters (at create, at
// nxrt_bridge_audio_apply, and live before each IAudioRenderer RequestUpdate), the device list for the Audio output
// row from nxrt_bridge_audio_devices. The port then keeps only those values. SPDX-License-Identifier: MIT
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "nxglue_rt_bridge.h"
#include "syshost_plat.h"
#include "bridge_internal.h"

static AudiohostInstance *g_audio;
static AudiohostHost g_ahost;
static NxrtAudioBridgeConfig g_acfg;
static AudiohostOutput *g_output;   // (made here: config.backend)

static void a_log(void *ctx, int level, const char *msg) {
    (void)ctx, (void)level;
    char t[1024];
    size_t n = strlen(msg);
    snprintf(t, sizeof t, "%s%s", msg, n && msg[n - 1] == '\n' ? "" : "\n");
    nxrt_host_log(t);
}
// The renderer reads what the game's voice parameters point at (wave buffers, ADPCM coefficients and contexts) from
// its own thread. An address outside the guest window (a voice whose parameters are stale or not set up: one game,
// a few seconds after start) reads as not mapped (NULL: the renderer plays nothing from it) instead of faulting.
static void *a_g2h(void *ctx, uint64_t ga, uint64_t size, int write) {
    (void)ctx, (void)write;
    if (!ga) return NULL;
    const NxrtLayout *l = &nxrt_game()->layout;
    if (ga < l->guest_lo || ga >= l->guest_hi || size > l->guest_hi - ga) {
        static _Atomic int logged;
        if (logged++ < 8) {
            char t[160];
            snprintf(t, sizeof t, "[audio] guest address %llx + %llx outside the guest window: not read\n",
                     (unsigned long long)ga, (unsigned long long)size);
            nxrt_host_log(t);
        }
        return NULL;
    }
    return nxrt_g2h(ga);
}
static uint32_t a_event_create(void *ctx, uint32_t *readable) { (void)ctx; return nxrt_bridge__event_create(readable); }
static void a_event_signal(void *ctx, uint32_t id) { (void)ctx; nxrt_bridge__event_signal(id); }
static void a_thread_name(void *ctx, const char *name) { (void)ctx; nxrt_host_thread_name(name); }

AudiohostInstance *nxrt_bridge_audio(void) { return g_audio; }
AudiohostOutput *nxrt_bridge_audio_output(void) { return g_output; }

static void a_os_write(void *ctx, uint64_t ga, uint64_t size) { (void)ctx; syshost_plat_os_write(ga, size); }

// The port's values (the audio-port config's getters).
static const char *p_device(void) {
    const char *d = g_acfg.audio_device ? g_acfg.audio_device(g_acfg.port_ctx) : NULL;
    return d ? d : "";
}
static uint32_t p_volume(void) { return g_acfg.volume_percent ? g_acfg.volume_percent(g_acfg.port_ctx) : 100; }

void nxrt_bridge_audio_apply(void) {   // (the port's settings are read: its saved choice and Volume)
    if (!g_output) return;
    audiohost_out_select(g_output, p_device());
    audiohost_out_set_gain(g_output, p_volume());
}
void nxrt_bridge_audio_select(const char *name) { if (g_output) audiohost_out_select(g_output, name ? name : ""); }
void nxrt_bridge_audio_display(const char *display) { if (g_output) audiohost_out_set_display(g_output, display ? display : ""); }
uint32_t nxrt_bridge_audio_devices(const char **names, uint32_t cap) {
    return g_output ? audiohost_out_devices(g_output, names, cap) : 0;
}
// hos.c, before each request to a sys-host object: the menu values the renderer reads at RequestUpdate (cmd 4 / 10).
void nxrt_bridge__audio_before_request(const char *object, uint32_t cmd) {
    if (!g_output || (cmd != 4 && cmd != 10) || !object || strcmp(object, "IAudioRenderer")) return;
    if (g_audio && g_acfg.reverb) audiohost_set(g_audio, AUDIOHOST_SET_REVERB, g_acfg.reverb(g_acfg.port_ctx));   // (live)
    audiohost_out_set_gain(g_output, p_volume());   // (Volume, live)
}

static int make_output(void) {
    AudiohostOutConfig c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c, c.abi = NXGLUE_ABI, c.backend = g_acfg.backend, c.log = a_log;
    c.settings_prefix = g_acfg.settings_prefix, c.device = p_device(), c.cache_dir = g_acfg.data_root;
    uint32_t v = p_volume();
    c.volume = v ? v : 1;   // (0 in the config means 100: a muted menu is set to 0 below)
    if (audiohost_out_create(&c, &g_output) != 0) { g_output = NULL; return -1; }
    if (!v) audiohost_out_set_gain(g_output, 0);
    return 0;
}

NxrtErr nxrt_bridge_audio_init(const NxrtAudioBridgeConfig *cfg) {
    if (g_audio) return NXRT_E_STATE;
    if (!cfg || cfg->size < offsetof(NxrtAudioBridgeConfig, work_buffer) + sizeof cfg->work_buffer ||
        !NXGLUE_ABI_OK(cfg->abi)) return NXRT_E_ARG;
    if (!nxrt_game() || nxrt_bridge_hos()) return NXRT_E_STATE;   // (after nxrt_init, before nxrt_bridge_hos_init)
    memset(&g_acfg, 0, sizeof g_acfg);
    memcpy(&g_acfg, cfg, cfg->size < sizeof g_acfg ? cfg->size : sizeof g_acfg);   // (an older, shorter config: the rest 0)
    if (g_acfg.out && g_acfg.backend) return NXRT_E_ARG;   // (one output: the port's, or the one made here)
    if (g_acfg.backend && make_output()) {
        nxrt_host_log("[audio] audio-host: the library output could not be made (audio services off)\n");
        return NXRT_E_STATE;
    }
    memset(&g_ahost, 0, sizeof g_ahost);
    g_ahost.size = sizeof g_ahost, g_ahost.abi = NXGLUE_ABI;
    g_ahost.log = a_log, g_ahost.g2h = a_g2h, g_ahost.event_create = a_event_create, g_ahost.event_signal = a_event_signal;
    g_ahost.os_write = a_os_write;   // (the platform layer's soft write tracking: before audio-host writes guest pages)
    g_ahost.thread_name = a_thread_name;   // (settings: audio-host's own rule, AUDIOHOST_<X> then <prefix>_<X>)
    AudiohostConfig ac;
    memset(&ac, 0, sizeof ac);
    ac.size = sizeof ac, ac.abi = NXGLUE_ABI, ac.host = &g_ahost, ac.guest_abi = g_acfg.guest_abi;
    ac.settings_prefix = g_acfg.settings_prefix, ac.out = g_output ? audiohost_out_get(g_output) : g_acfg.out;
    ac.work_buffer = g_acfg.work_buffer;
    if (audiohost_create(&ac, &g_audio) != AUDIOHOST_OK) {
        nxrt_host_log("[audio] audio-host: create failed (audio services off)\n");
        g_audio = NULL;
        if (g_output) audiohost_out_destroy(g_output), g_output = NULL;
        return NXRT_E_STATE;
    }
    nxrt_bridge__set_audio(g_audio);
    if (g_output) nxrt_bridge__set_audio_hook(nxrt_bridge__audio_before_request);
    return NXRT_OK;
}

void nxrt_bridge_audio_shutdown(void) {   // tests: after nxrt_bridge_hos_shutdown (no guest thread running)
    if (!g_audio) return;
    nxrt_bridge__set_audio(NULL);
    nxrt_bridge__set_audio_hook(NULL);
    audiohost_destroy(g_audio);
    g_audio = NULL;
    if (g_output) audiohost_out_destroy(g_output), g_output = NULL;   // (after every stream is closed)
}
