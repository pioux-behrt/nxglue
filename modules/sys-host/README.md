# sys-host

A library of Horizon OS system services (the Switch's audio renderer, shared fonts, time, accounts, settings, file
system, ...) for static recompilations of Switch games. The recompiled game calls these services as it would on the
console; sys-host answers them on a desktop OS. It pairs with gfx-host (graphics) and has no graphics of its own. MIT.

sys-host is an independent project. It is not affiliated with, endorsed by or sponsored by Nintendo. It contains no
Nintendo code, SDK headers, fonts, sounds or other game data, and none may be added to it: game data stays with each
port and on the player's own device. Characterisation recordings made from a game stay on the machine that made them
(`tests/golden-local/`, git-ignored).

## Status

**Pre-release 0.2.3 (ABI 3; see CHANGELOG.md).** Not frozen before v0.3.0. Later milestones (M2: audren / audout, settings, menu rows) are in the CHANGELOG; the text below is the M0/M1 history.

M1 (2026-11-13): the font module (pl) is in and its tests pass; run `build/fontprobe` (`make tools`) to see which
shared font a machine gives. M0 (2026-11-13): the skeleton. The public header, the create/destroy path, the ABI and seam checks, the test harness,
the fakes and the recording / replay tools exist. **No service is in the library yet**: `syshost_service_open`
answers 0 for every name (the port keeps its own service), `syshost_pl_font` is the one real module (M1). The
tests for the next modules are written and marked as expected failures:

| Module | Milestone | Expected-fail tests now |
|---|---|---|
| audren / audout | M2 | `t_audren`: REV9+ effect out-status stride 0x90, REV8 0x10, no overrun; golden replays of a recorded title screen |
| hwopus | r6 (prop/main/hwopus) | `t_hwopus`: decode equals a libopus reference on packets encoded in the test (all rates, mono / stereo / 5.1 multistream), work-buffer formula, validation and error results; `build/hwopusbench` CPU cost |
| time, acc, set, am, ... | M3 | golden replay of recorded `time:` traffic |

The plan and the reasons are in the design note (outside this repo).

`docs/STANDALONE.md`: sys-host alone (what it needs, the minimal integration, `examples/minimal.c`).

## Layout

- `include/syshost.h`: the public, Horizon-facing API (`SYSHOST_ABI`). Contract: `CONTRACTS.md`.
- `src/front/`: the Horizon front end (instance, settings, the service table; services land here per milestone).
- `src/back/`: the back end (clock and timers, audio sinks, files, OS font sources), internal (`syshost__back_*`).
  It compiles with only its own folder on the include path and names no console service (`make seam-check`).
- `src/settings/settings.tsv`: every `SYSHOST_*` setting; `docs/SETTINGS.md` is generated from it.
- `tests/th.h`: the test harness (one forked child per test; `TH_XCASE` = expected failure, an unexpected pass fails).
- `tests/fake/`: fake host table and fake back ends (guest memory arena, events, virtual clock with deterministic
  timers, in-memory files with a mods overlay, OS font source and synthetic sfnt files, scripted pads and keyboard).
- `tests/unit/t_*.c`: unit tests. `tests/abi/`: layout asserts. `tests/seam/`: files the seam check must refuse.
- `tools/rec/`: the recorder a port links in a scratch build (`hhrec.h`), the replay engine and `hhreplay`.

## Build and test

```
make            # build/libsyshost.a
make test       # unit tests + seam-check + settings-check + abi-check
make test-golden  # replays local recordings listed in tests/golden/expect.tsv (SKIP when absent)
```

Needs a C11 compiler and POSIX threads. `abi-check` also uses clang, g++ / clang++ and arm-linux-gnueabihf-gcc
when they are installed (each one missing is skipped with a message).

## Recording (characterisation of today's port code)

Replaying a whole port session (audio determinism check, 11-19): build the port against a library made with
`SYSHOST_REC_TAP=1 make` (the recorder tap, `tools/rec/hhrec_tap.c`: it records the IPC of the services in `NXGLUE_DEBUG_TRACE=rec_services`
and every piece of guest memory they read, kind 5 MEM, so no port patch is needed), run it with `NXGLUE_DEBUG_TRACE=rec=<file>
NXGLUE_DEBUG_TRACE=rec_services=audren:u,audout:u,hwopus NXGLUE_DEBUG_TRACE=rec_max=1000000 NXGLUE_DEBUG_TRACE=rec_max_mb=3500 <PFX>_AUDIO_LOCKSTEP=1`, then
`build/hhreplay golden <file> --pcm` on each build: the PCM hash and the "replies hash" must be equal. Live lockstep PCM is not
equal between two runs: the update contents the guest sends differ run to run. Recordings are game-derived: local only.

Before a service moves in, record what a port answers today and replay it against sys-host:

1. Services sys-host already serves: build with `SYSHOST_REC_TAP=1` as above (no patch). A service still answered by port
   code: in a scratch worktree (never a port's or the library's branches), wrap the service handler call in the IPC request
   handler (core/rt `nxrt_ipc_handle_request`) with `hhrec_ipc_begin` / `hhrec_ipc_end`, and the port's audio frame
   submit with `hhrec_pcm` (`tools/rec/hhrec.h`; one file defines `HHREC_IMPLEMENTATION`). Everything is
   off unless `NXGLUE_DEBUG_TRACE=rec` is set. (The first port's patch for its own runtime is gone: that runtime moved into core/rt.)
2. Run the port with `NXGLUE_DEBUG_TRACE=rec=<file> NXGLUE_DEBUG_TRACE=rec_services=audren:u,audout:u,time:` (other knobs in `hhrec.h`),
   audio on (the renderer only runs with audio), a scratch save folder and a timeout.
3. Put the file in `tests/golden-local/<name>.hhrec`, list it with `build/hhreplay list <file>`, and add a row to
   `tests/golden/expect.tsv` (the row is ours; the recording never leaves the machine).
