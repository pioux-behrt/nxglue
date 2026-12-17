# audio-host contracts

This document is for someone who writes tests from it and `include/audiohost*.h` alone. Where it and other prose differ,
this document is the contract. It describes the present; its history is in git and CHANGELOG. A public struct or call
that changes meaning steps the one library version `NXGLUE_ABI` (top-level CONTRACTS 3); additions at the tail of a
size-gated struct and new calls do not.

## 0. Common rules
- audio-host is a library of its own. Calls go one way: an embedder (core/rt's bridge, or
  sys-host, which forwards the audio services) calls audio-host; audio-host never names, includes or calls the embedder or any
  other module. `make seam-check` and `make nm-check` enforce this.
- Every struct an embedder fills starts with `size` (and `abi` where it has one). Fields past the caller's `size` read as 0.
- No game data, no game names, no title ids anywhere in the module.

## 1. Layers and archives
| Layer | Sources | Archive | May see |
|---|---|---|---|
| core | `src/core` | `libaudiohost_core.a` | `include/audiohost_core.h`, libc, libm, the vendored libopus. No threads, no device, no console words. |
| back | `src/back` (null, hash, legacy outputs; the library output: device rule, profile table, calibration; the POSIX clock) | outputs in `libaudiohost_core.a`, the clock in `libaudiohost.a` | `include/audiohost_out.h` (no thread library: a spin lock) |
| sdl | `src/sdl` (the SDL3 back end) | `libaudiohost_sdl.a` | `include/audiohost_out*.h`, SDL3 |
| front | `src/front` (audren:u, IAudioRenderer, IAudioDevice, audout:u, IAudioOut, hwopus) | `libaudiohost.a` | `include/`, `src/core` |
Link `libaudiohost_sdl.a` and `libaudiohost.a` before `libaudiohost_core.a`. No other library's archive carries
audio-host's objects; sys-host's `libsyshost.a` is a linker script naming them on ELF targets.

## 2. Front API (`include/audiohost.h`)
- `audiohost_create(cfg, &inst)`: `cfg->abi` and `cfg->host->abi` must be `NXGLUE_ABI`, else `AUDIOHOST_E_ABI`.
  `host->g2h` is required (`AUDIOHOST_E_INVALID`). `out` NULL = the null output (silent, real-time pacing); `clock` NULL
  = the POSIX clock. `work_buffer` = the GetWorkBufferSize answer (0 = 0x200000; the AUDREN_WORK_BUFFER setting wins).
- `audiohost_service_open(inst, name)`: `audren:u`, `audout:u`, `hwopus` -> an object id (non-zero), else 0.
- `audiohost_object_request(inst, id, req, resp)`: the IPC command on that object. `AUDIOHOST_E_NOT_FOUND` = no such id.
  New objects are returned in `resp->objects` (at most 8) and are audio-host ids.
- `audiohost_object_release(inst, id)`: the guest closed it (renderers and audio outs stop; decoders free). Unknown ids are a no-op.
- `audiohost_reset(inst)`: stops every renderer, audio out and decoder and empties the object table (call before the
  guest memory goes away: they read it). `audiohost_destroy` = reset + free.
- `audiohost_set / audiohost_get(inst, AUDIOHOST_SET_REVERB, v)`: the reverb switch (default on).
- `AudiohostReq`, `AudiohostResp`, `AudiohostBuf` have the framework's IPC layout (the embedder copies them field for field).
- `AudiohostHost`: `log`, `g2h` (required), `os_write`, `event_create` / `event_signal` (the renderer's and audio out's
  events), `thread_name`, `setting` (the settings hook: when set, every setting is read through it and nothing else).

## 3. Services (the behaviour of sys-host CONTRACTS 4.2 and 4.5)
- audren:u / IAudioRenderer / IAudioDevice and audout:u / IAudioOut: as sys-host CONTRACTS 4.2 describes, including the
  refusal of a renderer whose sample count exceeds the render block (result 0x4F9).
- hwopus / IHardwareOpusDecoder: as sys-host CONTRACTS 4.5 describes. Log text names `NXGLUE_DEBUG_TEST=hwopus`. It decodes
  with the one vendored libopus (section 4: 1.5.2 fixed-point), so its PCM equals the SDK rows' for the
  same packets; the console service's own arithmetic is not known (UNVERIFIED).
- Producer threads: the audren timer and the audout timer each ask, on their first tick and on their own thread,
  for real-time scheduling (Linux: SCHED_FIFO priority 1 with SCHED_RESET_ON_FORK: processes started from it begin
  at the normal policy, threads made with the default inherit attribute keep it; refused -> nice -10, refused -> unchanged; macOS: a
  preemptible time-constraint policy for the period; other systems: nothing). A refusal is logged once per instance
  and outcome (info level, `[audio] <thread> thread: real time refused ...`) and never stops or changes the audio.
  Lockstep renderers do not ask. `AUDIO_RT=0` (section 6) turns the request off. A producer granted real time whose
  ticks run a whole period or more 8 times in a row goes back to the normal policy (one log line): it never holds a core. The policy ends with the timer thread;
  an embedder clock that reuses its threads across timers must reset their policy itself.
- Output: PCM float frames to the `AudiohostOut`; one PCM hash on x86-64 and AArch64 (design Q8: built with
  `-ffp-contract=off`; `tests/unit/t_synth.c` pins it).

## 4. Core API (`include/audiohost_core.h`)
The Opus decoder (create with `streams` 0 = one plain decoder, else a multistream decoder; decode, reset, packet
samples, final range, error strings). One libopus behind it, `third_party/opus` 1.5.2, a plain C fixed-point build
(`third_party/opus-config/config.h`: no SIMD, no float API, no DNN), symbols hidden; hwopus and section 8 both use it. The general mixer graph is internal (`src/core/core_internal.h`).

### 4.1 The CTR voice engine and mixer (`src/core/ctr_voice.c`, `ctr_mix.c`)
A console-neutral engine for the 3DS-family DSP voice model; the caller's front (sys-host's dsp service) decodes its
own shared-memory layout into these calls and writes the status back. No threads, no device: one instance, one
thread at a time. Design after zakuro-core `dsp_voices.rs` / `dsp_mixer.rs` (MIT, fearkov), re-implemented in C.
- `audiohost_ctr_create(cfg, &c)`: `cfg->size` first; `mem(user, addr, len)` is required (NULL = not all readable);
  `aux` (the HOOK buses) and `log` optional. -1 bad argument, -2 out of memory. `audiohost_ctr_destroy`.
- 24 voices (`AUDIOHOST_CTR_VOICES`). Defaults: off, PCM16 mono, rate 1, polyphase, gains 0, filters off, history 0.
  A front applies one frame's changes in the order reset, clear_queue, enable, sync, rate, interp, adpcm_coefs, gain,
  filters / simple / biquad, format, extend, queue; then calls `audiohost_ctr_frame`; then reads each voice's status.
- Formats: PCM8 (signed, x 256), PCM16 (little-endian), DSP-ADPCM (8-byte frames: header = predictor << 4 | scale, 14
  nibbles high first; decoded by the core's `adpcm_next`, unchanged). Stereo = interleaved; ADPCM is mono. A buffer's
  address is read with its low 2 bits clear. A buffer takes the voice's format at `queue` time.
- Queue (at most `AUDIOHOST_CTR_QUEUE_MAX` = 32 waiting; more = -1 and a log line): the lowest id waiting starts first
  (the earlier queued of equal ids). A looping buffer stays queued and plays again each time the one at hand ends, until
  a lower id is waiting or the queue is cleared. Only a buffer's first pass starts at its `play_position`. A started
  buffer with `has_adpcm` sets the history (yn1, yn2) first; without it the history runs on from the last sample decoded.
  An ADPCM buffer is decoded when it starts; one that starts again with the same bytes, coefficients and history is not
  decoded again. An ADPCM buffer not in memory plays silence; a PCM buffer not all in memory is read a sample at a time.
- Frames: when a voice has nothing at hand at a frame's start and no buffer followed on, a waiting buffer starts and
  the frame is silent for it (it plays from the next frame); with nothing waiting the voice switches off (status:
  enabled 0, buffer_update 1, last_buffer_id = the one it finished, current 0, position 0). Within a frame, buffers
  follow each other without a gap; one that ran out on the frame's last sample is followed from the next frame's first.
- Rate (f32, <= 0 or not finite = 1) and interpolation, in f64: each output sample reads input `at` (= length -
  remaining, clamped to the last) and consumes `floor(fraction + rate)` inputs (at most what is left); the fraction is
  what remains. None, or a fraction of 0: the input sample. Linear: `trunc(x0 + (x1 - x0) * fraction)` (x1 clamped to
  the last). Polyphase (ours; the reference played it as linear): an interpolating windowed sinc, 8 taps at inputs
  -3..+4, Kaiser beta 6, cut at half the input rate, 256 phases + 1 (nearest), Q15 taps summing to 32768, rounded
  output; taps past the last input read the last, taps before the buffer read the last 3 samples of the buffer before
  it (zeros after a reset). Against the same filter in double at the exact fraction: RMS error -71.9 dBFS (rate 0.8,
  two tones) and -100.1 dBFS (rate 1.25); the test asserts <= -60 dBFS.
- Filters after the frame (both channels; on the samples played): one-pole `y = clamp16((b0 x + a1 y1) >> 15)`, then
  biquad `y = clamp16((b0 x + b1 x1 + b2 x2 + a1 y1 + a2 y2) >> 14)` (sums wrap at 32 bits). Switching one off forgets
  its state and coefficients; `simple` / `biquad` switch theirs on.
- Gains: per voice 3 mixes x 4 channels (channels 0, 2 take the left input, 1, 3 the right). Each mix sample adds
  `(int32) (gain x sample)` in f32 (saturating; the 32-bit mix sum wraps). A `gain` call fades that mix from the gains
  before it over the next frame: `(from + (to - from) x i / 159) x sample`. A voice that is off adds nothing.
- Mixer: mix 0 to the master; mixes 1 / 2 are AUX A / B: OFF (unchanged), HOOK (`cfg->aux(user, bus, send, ret)`;
  `ret` starts as a copy; the caller adds any frame of delay its own protocol has), REVERB (the core's reverb, 4
  channels, parameters as Q14 of the given floats), DELAY (the core's delay, 4 channels; delay_ms <= delay_max_ms <=
  10000). The effects run at 32 samples a millisecond (their times read about 2 % short at 32728 Hz). Bad parameters
  = -1 and the bus is OFF. Master volume and the two return volumes (f32, default 0; not finite = 0): each mix at a
  non-zero volume adds per sample, in f32: stereo `L = clamp16((a + c) x vol)`, `R = clamp16((b + d) x vol)`; mono
  `(a + b + c + d) x vol / 2` both sides; the running output is clamped to s16 after each mix.
- `audiohost_ctr_frame(c, s16, f32)`: `AUDIOHOST_CTR_FRAME` = 160 stereo samples at `AUDIOHOST_CTR_RATE` = 32728 Hz
  (f32 = s16 / 32768). Submit f32 to an `AudiohostOut` stream opened at 32728 Hz, 2 channels: the output resamples to
  the device. `audiohost_ctr_mix_samples(c, m, ch)`: a mix after its AUX, for tests and taps.
- Not here: AAC (no title of the first port needs it), the 3DS shared-memory layout (the front's).
- Tests: `t_ctr` (synthetic only).

## 5. Outputs and clock (`include/audiohost_out.h`)
### 5.1 The built-in outputs
`AudiohostOut` {open, submit, queued, period, close}; `audiohost_out_null`, `audiohost_out_hash_init` (FNV-1a 64 over the
submitted bytes, seed `AUDIOHOST_OUT_FNV_SEED`), `audiohost_out_legacy_init` (a size-gated function table; -1 if too
short), `audiohost_clock_posix`. `queued` may answer `AUDIOHOST_OUT_NO_QUEUE` (no device queue: real-time pacing).

### 5.2 The library output: `audiohost_out_create(cfg, &o)`
audio-host owns the device. `AudiohostOutConfig` {back end, log, setting hook, settings prefix, saved device,
volume, cache folder, facts, monotonic clock}; `audiohost_out_get(o)` is the `AudiohostOut` for `AudiohostConfig.out`
(sys-host: `SyshostConfig.audio_out`; core/rt: `NxrtAudioBridgeConfig.out`). Ports delete their own sinks.
- Device rule (owner 12-10: the default follows the display, not the OS default): (1) an empty / `display` choice
  (the default; the row's "Display (default)") plays on the audio device of the display that shows the game window: the
  embedder names that display (`audiohost_out_set_display`, SDL's display name; core/port publishes it from the frame
  hook when it changes); on Linux the library maps it display -> DRM connector (named in it, else by EDID monitor name,
  else the only connected one) -> ALSA card / PCM device (an ELD control naming the same monitor; else the one plugged
  HDMI / DP jack when one display is connected; else the card named after the connector, HDMI-A-n -> `...hdmi<n-1>`,
  DP-n -> `...dp<n-1>`) -> sound server sink (`pactl list sinks`, LC_ALL=C) -> back-end device (sinks by serial and
  devices in the order they appeared must agree in full), logged as `[audio] display "<name>": device "<dev>" (<how>)`;
  the display not known yet, without audio, or not mapped: the OS default; the lookup reruns only when the display or
  the device list changes; (1b) a `system` / `default` / `System default` choice opens the OS default and follows it
  (the back end migrates default streams); (2) a saved name that is present is opened by name (exact, then
  case-insensitive, then an 8+ character prefix either way); (3) a saved name that is absent, at start or after an
  unplug, plays on the display's device (else the OS default) with one log line `(not connected: the display's device
  until it returns)` / `(not connected: the system default until it returns)`, and moves back when it reappears. A back
  end names repeated devices `<name> #2`, `<name> #3` in the order they appeared (four "Built-in Audio Stereo" sinks on
  rock5), so each is a choice of its own; (4) no driver or
  no device: no stream / `AUDIOHOST_OUT_NO_QUEUE` (real-time pacing), retried when the list has a device. The list is
  re-read about once a second on a stream's own thread; a stream reopens on its own thread (generation counter).
- Rows the library applies: Volume (`audiohost_out_set_gain`, percent 0 .. 200, live, per stream),
  Audio output (`audiohost_out_devices` for the list, `audiohost_out_select` for the choice, `audiohost_out_current`
  for what plays). Log lines keep the ports' text: `[audio] output: ...`, `[audio] playback devices (n): ...`,
  `[audio] <who> stream on "..."`, `[audio] choice stored: ...`.
- `NXGLUE_AUDIO_API=null` = no device stream (benches); `NXGLUE_DEBUG_TEST=audio_wav` = a float WAV tee (`%s` = the stream name).

### 5.3 Profile table (`src/back/profiles.tsv`, compiled in)
Rows match device facts (`AudiohostOutFacts`: os, os-release id, device-tree SoC, the driver that came up = server, the
device's transport from its name); the most specific row wins. Knobs: api (`sdl`, `sdl:<driver list>`, `null`),
period, target, grow, extra_ms. Overrides, highest first: `NXGLUE_AUDIO_API`,
`NXGLUE_AUDIO_LATENCY` (`auto`, `low`, `safe`, `fixed:<period>[/<target>]` in frames), the table. Seed: Linux uses `sdl:pipewire,pulseaudio`,
never SDL's alsa driver; PipeWire 48 kHz / 1024; a dummy sink is not calibrated and does not grow (a dummy sink: by its name, or any device of a dummy driver, e.g. SDL's `dummy`); bluetooth +40 ms,
network sinks +60 ms. No port names; board names only in the note column.
The front paces on `period()` (2 periods + 1 block queued; audout 2 periods): the library output answers the device
period for `auto`, half of it for `low`, double for `safe`, `target / 2` for a table or override target, plus extra_ms.

### 5.4 Latency calibration
`audio_latency = auto`: for each output device without a cache line, a silent trial at create (during boot) or at the
reopen after a device change: periods 256, 512, 1024 in that order, 200 ms each, measured on the device's callback
thread; the first with no callback later than 2 periods and 99 % of the gaps within 1.5 periods is kept, else the
table's period. Under 1 s (logged with its time). Cached as `<backend>:<driver>:<device>\t<period>` in
`<cache_dir>/audio-latency.tsv` (or `NXGLUE_AUDIO_CACHE`). Runtime: 3 underruns (queue drained while frames still
came in) inside 10 s step the period up once (x2, at most 4096), saved, the streams reopen. `low` / `safe` /
`fixed:<period>`: no calibration, no step.

### 5.5 Back end seam (`AudiohostOutBackend`, size first)
{start(drivers) -> driver name or NULL, stop, devices, default_device, open(device, rate, channels, period), submit,
queued, period, set_gain, device_of, close, trial}. Required: start, open, submit, queued, close.

### 5.6 SDL3 back end (`include/audiohost_out_sdl.h`, `libaudiohost_sdl.a`)
`audiohost_out_backend_sdl()`. start sets `SDL_HINT_AUDIO_DRIVER` to the driver list when SDL audio is not up yet;
open sets `SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES` to the period; trial uses a callback stream feeding silence.

## 6. Settings
Every name is `AUDIOHOST_<X>`, a row of `src/settings/settings.tsv` (`make settings-check`). Without a settings hook a
name reads the environment as `AUDIOHOST_<X>`, then `<settings_prefix>_<X>`. So `NXGLUE_DEBUG_LOG=audio_hash` style names keep
working unchanged.

## 7. Tests
`make test`: unit tests (fakes only), seam-check (per layer, plus the one-way rule and a self-test), settings-check,
nm-check, abi-check, vendor-check, test-sdl (SDL's dummy driver; skipped without SDL3 headers). `t_out` covers 5.2-5.5 on a
fake back end and clock. `tools/ahplay` is the board smoke (G3). `t_synth` pins the PCM and response hashes of a scripted session at revisions 4, 8, 10.

## 8. SDK API rows (`include/audiohost_sdk.h`)
- `audiohost_sdk_table(&n)` / `audiohost_sdk_families(&n)`: rows and families in the shared row format
  (`include/nx_sdk_row.h`, a byte-identical copy of `shared/sdk/nx_sdk_row.h`). tools/sdkbind reads them beside the
  other libraries' tables; a port's runtime registers the table like any other. `audiohost_sdk_opus_decoders(&total)`:
  live host decoders and the count made since start (tests, logs). The front API does not depend on it.
- Family `codec.packet` (L0): `nn::codec::GetOpusPacketSize(unsigned char const*, unsigned long)`: payload size from
  the 8-byte packet header (big-endian payload size, big-endian final range) + 8, or 0 when the payload is over 1500
  bytes; the size argument is not read.
- Family `codec.opus` (L1, members: every export whose mangled name holds `15OpusDecoderTypeE`): Initialize, Finalize,
  Reset, GetSampleRate, GetChannelCount, DecodeInterleaved on `nn::codec::OpusDecoderType`. The host decoder sits in a
  side table keyed by the guest work buffer; the work buffer is never read or written. The struct's fields are written
  as the SDK writes them (+0 / +8 work buffer, +0x10 work size, +0x18 rate, +0x1c channels, +0x20 reset-pending byte:
  Reset sets it, the next decode resets and clears it, Initialize leaves it, Finalize zeroes +0..+0x1f only).
  Results (codec module descriptions): 0 ok; 6 packet under 8 bytes, payload past the size, or no TOC byte; 4 invalid
  packet (libopus), a reset that failed, or a struct no Initialize made; 7 output smaller than samples x channels x 2;
  8 Initialize refused (rate not 8/12/16/24/48 kHz, channels not 1-2); 9 libopus internal error; 5 unimplemented.
  Errors write nothing. A decode writes samples x channels s16 values, the consumed size (u64: payload + 8) and the
  samples per channel (s32). One lock covers the table and every decode (the SDK also decodes under one global mutex).
  `GetOpusDecoderWorkBufferSize` is not a member and stays lifted: it answers the size of the SDK libopus's own state.
- Decoding is the core's Opus decoder (section 4: the one vendored libopus, 1.5.2 plain C fixed-point, the SDK copy's
  arithmetic), one plain decoder per work buffer.
  Evidence (research unlift-opus-20261119, step 2): the SDK's own libopus run natively (qemu-aarch64) on 54,275
  recorded packets (17 streams) gives the PCM of upstream fixed-point 1.1.1 and 1.1.2 (the SDK
  modules of four games alike); fixed-point 1.1.3 to 1.5.2 agree with each other and differ from it by 1 LSB on most packets;
  float 1.6.1 differs from all and between x86-64 and AArch64. Mode F (a port's dual build) compares the rows with the
  lifted SDK code on those packets plus synthetic calls. With 1.5.2 the rows are NOT bit-exact with the SDK (1.1.2 or 1.5.2).
- Tests: `t_sdk_codec` (rows, fields, results, reset, decode equal to the fixed decoder with matching final ranges on 8
  rate / channel / mode configurations, 6 threads), `sdk-lint` (the c++filt lint, `tests/sdk_lint.sh`, a copy of the
  framework's).
