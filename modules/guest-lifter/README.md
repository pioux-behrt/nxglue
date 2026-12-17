# guest-lifter

guest-lifter is the shared AArch64 static-recompilation lifter and CPU runtime for the gfx-host ports. It holds:
- the generator: NSO module -> C (glgen, `modules/guest-lifter/glgen`, C++)
- the CPU headers that the generated C compiles against (`include/guestlifter/`)
- the dispatch and profiler runtime (`src/`)
- the shared `make gen` rules (`mk/guestlifter.mk`)

Each port vendors an exact copy pinned by hash, and describes itself in one `guestlifter.profile`.

Status: **0.2.3** (version matches the libraries since 0.1.2; on 0.1.1: a32 frontend (r4), coldmode, NCE, patch goto labels; see CHANGES.md), private and local,
CONTRACTS r1 / GUESTLIFTER_ABI 1. The v021 import (PROVENANCE.md) plus the union
features: Unicorn-free gen (jtemu), libsig/llm names (opt-in), the ADR table base, JT window 48, the lifter pair /
CAS / MOD0 seed skip, and `preempt = loop_edge` (opt-in). With the import port's profile (the v021 values of each feature),
regenerating that port through guest-lifter gives C byte-identical to its v021-int 267d7b0.
Licence: MIT. For the origin chain (LAS Recomp -> Power Moon Recomp -> the import port), see PROVENANCE.md.

## Layers (the 11-14 design)
1. CPU front ends: AArch64 (`lifter.py`, `simd_c.py`, `reglocal.py` emit) and, from r4 (draft), AArch32 in
   `guestlifter/a32/` (the A32 port's lifter: profile `arch = a32`, regs mem, no Thumb; headers `include/guestlifter/a32/`;
   runtime layer `src/a32/`: dispatch32, svc32, sjlj32, divide32, fnprof32, CONTRACTS r5 draft).
   ILP32 belongs to the platform/ABI layer.
2. Host-neutral core: CFG and function boundaries, jump tables through jtemu, the C emitter, vlocal/SIMD, and the
   profile options (preempt, later barrier): `gen.py`, `jtemu.py`, `analyze.py`, `coldmark.py`, `gl_names.py`.
3. Runtime with host back ends (linux / windows / macos: faults, fibers, preemption, write marks): today
   `src/dispatch.c`, `src/fnprof.c`, `include/guestlifter/*.h` and the hooks the port provides (CONTRACTS.md 2).
4. Guest platform: switch (`nso.py`, MOD0, module bases from the profile, SVC hooks); room for others later.
(Layers 1, 2 and 4 named the Python files, deleted 11-25; glgen has the same layers in modules/guest-lifter/glgen:
ir/, a64/, emit/, a32/.)

## Layout
```
guestlifter/        (deleted 11-25: the Python generator; glgen in modules/guest-lifter/glgen is the generator)
include/guestlifter cpu.h cpu_local.h simd.h simd_fp.h hooks.h
src/                dispatch.c fnprof.c
mk/guestlifter.mk   guestlifter-gen / guestlifter-check rules
tools/              vendor.sh check.sh regen-diff.sh shipped.sh
(glgen, the C++ generator: ../../modules/guest-lifter/glgen; was cpp/)
tests/              fixtures/*.s (our own asm) + fixtures/nso/ (their NSOs) test_glgen.sh glgen_unit.cpp test_names.py mknso.py
                    golden/ profiles/ stubs/ oracle/ (Unicorn oracle tests, local only: SKIP without Unicorn)
MANIFEST.sha256     sha256 + origin of every imported file (make check)
CONTRACTS.md        what a port provides/gets, the profile format, pinning, gates
```

## Sampling profiler (no code in lifted functions)
Env only, off by default: `GL_PROF_SAMPLE=1` (whole run) or `GL_PROF_SAMPLE=<from>:<to>` (presented frames).
Samples every host thread that runs guest code (hardware cycles through perf_event_open, else a thread CPU-time
timer) and writes the top functions to `GL_PROF_SAMPLE_OUT` (default `build/profsample.txt`; `f_<addr>` = lifted guest
function; raw PCs in `<out>.raw`) every `GL_PROF_SAMPLE_EVERY` s (default 5; 0 = at exit only) and at exit, so a game
ended by a bench still leaves a report. Also `GL_PROF_SAMPLE_MODE=auto|perf|timer`, `_PERIOD`, `_HZ`, `_TOP`. Source:
`include/guestlifter/rt/sampler_impl.h`; test: `tests/sampler/test_sampler.sh`.

## Use from a port
```
# once, and for each update:
~/guest-lifter/tools/vendor.sh <port>         # -> third_party/guest-lifter/ + third_party/guest-lifter.pin
# port Makefile:
include third_party/guest-lifter/mk/guestlifter.mk
gen: guestlifter-check guestlifter-gen
```
Write `guestlifter.profile` in the port root (CONTRACTS.md section 3; example: tests/profiles/ref-a64.profile).

## Checks
```
make check                    # manifest hashes
make test PY=<venv python>    # check + profile + golden generated C (needs clang, ld.lld, llvm-objcopy, llvm-nm)
make contract-check PORT=<port tree> PORT_INC=-I<gfx-host>/include
make proof PORT=<tree> PROFILE=<profile> BASE=<its own gen dir> OUT=<new dir> [ARCH=aarch64]
```
glgen is one C++ binary (no Python, no Unicorn; jump-table windows run in glgen's own interpreter, glgen/jtemu.cpp).
Generated output of a real game is game-derived: it stays local and is never committed.
