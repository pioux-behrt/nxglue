# Changelog

## Unreleased (0.3.0, AUDIOHOST_ABI 1)
- (S2L F1e one settings format, 12-11) `src/settings/settings.tsv` is in the one settings format of the module tables (17 columns; was name, type, default, meaning); `make settings-check` is the vendored shared generator's check (`tools/gen_settings.sh` + `tools/settings.conf`: format, every name read is a row, every row is read); `tools/settings_check.sh` is deleted.
- (S2L F1 one env prefix, 12-11) Every player setting of this library is read from the environment as `NXGLUE_<X>` alone (no module name, no port `<P>_<X>` / `<P>_VK_<X>` spelling; ini keys unchanged); the launcher settings too (`NXGLUE_DATA_ROOT`, `_DATA_XDG`, `_PCORE`, `_PCORE_GUEST`, `_AFFINITY`, `_GAMEDATA`, `_FFMPEG_DIR`, `_FFMPEG_SYSTEM_DIRS`; `<P>_LOG_APPEND` is gone). Settings lists mark such items with `SETDESC_F_ENV_NXGLUE`. Direct cut-over: the old names are not read. Guard: tools/check-env-names.sh (make check).

- The Audio output default is the display's device (owner 12-10, all ports): `audiohost_out_set_display` (additive) names
  the display that shows the game window; an empty choice plays on that display's HDMI / DP sink (Linux: connector ->
  ELD / jack / card name -> `pactl` sink -> device), else the OS default; `system` keeps the OS default; a saved device
  that is gone falls back to the display's device. The SDL3 back end lists devices in the order they appeared and names
  repeats `<name> #2` ... (a USB pad's headset jack no longer takes the game's sound when the OS makes it the default).

One library version (lib-rename S2L F2, review proposal 3, owner lib-api-versions 12-06): every `abi` field carries
NXGLUE_ABI (include/nxglue_abi.h, canonical shared/abi/nxglue_abi.h; 1); the per-part ABI numbers, their OLDEST floors,
sub-ABIs, per-header *_VERSION macros and *_abi() getters are gone. The old names are deleted, no bridge (owner 12-07): ports spell NXGLUE_ABI. Struct layouts are unchanged; fields added later go by size.

- The CTR voice engine and mixer (CONTRACTS r5, 4.1; AUDIOHOST_CORE_ABI 2, additive, OLDEST 1): `audiohost_ctr_*` in
  `include/audiohost_core.h`, `src/core/ctr_voice.c` + `ctr_mix.c`. 24 voices (PCM8 / PCM16 / DSP-ADPCM through the
  existing `adpcm_next`, mono / stereo, a buffer queue by lowest id with loops, play position and ADPCM context reload,
  interpolation none / linear / polyphase, one-pole + biquad filters, gains with a one-frame fade into 3 mixes x 4
  channels), AUX A / B (straight, a caller's hook, or the core's reverb / delay), the master at 32728 Hz in 160-sample
  frames for an `AudiohostOut` stream. Plain C structs: the 3DS shared-memory layout stays in the caller's front. Design
  after zakuro-core dsp_voices.rs / dsp_mixer.rs (MIT, fearkov), re-implemented in C; the polyphase filter is ours. AAC
  is not included. `adpcm_next`, the resampler and the renderer are unchanged. Tests: `t_ctr` (synthetic).

- REV15 voice parameters (no ABI step; a service fix): from audio renderer REV15 (SDK 20) each voice BiquadFilterParameter
  is the float form (enable, reserved[3], f32 numerator[3], denominator[2]: 0x18 bytes, was 0xC with Q14 shorts), so a
  VoiceInParameter is 0x188 bytes, not 0x170, and every field after the filters sits 0x18 later. The stride now follows
  the voices section size per voice (one line logs it). Read at 0x170, every voice but the first was garbage: two REV15
  ports (96 voices, section 0x9300) played wrong or no sound, one read an ADPCM coefficient pointer out of float data.
  Splitter destination biquads are unchanged (still not implemented). Found by shkankin/EoWRecomp 86e9b2e61e (MIT,
  Peiikai / EoWRecomp contributors); re-implemented here.

- Splitters (no ABI step; a service feature): the IAudioRenderer splitter section is parsed (states and destinations,
  0x70-byte destinations, 0x90 from REV12; the pre-REV5 destination-count rule; the REV13 explicit previous-volume
  reset). A voice or sub mix whose mix id is unused (0x7FFFFFFF) and whose splitter id is set plays into each
  destination's mix with that destination's volumes (voices ramped per buffer; a sub mix's k-th destination takes buffer
  k % buffers). Sub mix order follows splitter edges. Modelled on Ryujinx's SplitterContext (MIT). Games that route every
  voice through splitters (a port, REV11) were silent. Not done: REV12+ destination biquads (logged once), effect
  types 5-7. The unused-splitter warning now fires for the unused id 0x7FFFFFFF, not for negative ids.

- Every device of a dummy driver (SDL's `dummy`, `SDL_AUDIO_DRIVER=dummy` on headless benches) is a dummy sink
  (CONTRACTS 5.3; text only): no calibration, the table's period (1024), no underrun step. SDL names its one device
  "System audio playback device", so the name rule missed it: it calibrated 256 frames, which on x86 headless runs
  doubled a guest audio thread's CPU and gave a few underruns.

- The producers ask for real time (CONTRACTS r4, section 3; no ABI step): the audren and audout timer threads request
  SCHED_FIFO 1 (else nice -10) on Linux, a time-constraint policy on macOS, on their first tick. Refused, they play on
  at normal priority and log one line. A producer that runs a whole period 8 ticks in a row drops real time again. Setting `AUDIOHOST_AUDIO_RT` (default 1; `0` = do not ask). Idea from
  seedds/nxnative 2edad18 (MIT), our own code.

- One libopus: `third_party/opus` is now libopus 1.5.2, a plain C fixed-point build, for hwopus and the
  nn::codec SDK rows (CONTRACTS 8, `include/audiohost_sdk.h`, AUDIOHOST_SDK_VERSION 1). The float 1.6.1 copy and the
  symbol-localising step are gone. hwopus PCM changes (fixed-point arithmetic, equal to the SDK's own decoder).

- The library output (AH3, CONTRACTS 5.2-5.6, AUDIOHOST_OUT_ABI 2, additive): the device rule, Volume and Audio output
  applied by audio-host, the profile table (`src/back/profiles.tsv`, seeded from the AH1 board census), the latency
  calibration (`audio_latency=auto`, cached per device, one step up on underruns), the WAV tee, and the SDL3 back end
  (`libaudiohost_sdl.a`). `tools/ahplay`: the board smoke. sys-host's `libsyshost.a` no longer carries audio-host objects.

- New module (AH2): audren:u, audout:u and hwopus moved out of sys-host unchanged (PCM and response hashes pinned before
  the move). Three layers: `libaudiohost_core.a` (mixer kernels, Opus decoder, outputs) and `libaudiohost.a` (services).
  Settings are `AUDIOHOST_<X>` (with `<prefix>_<X>` unchanged). The vendored libopus 1.6.1 moved here.
