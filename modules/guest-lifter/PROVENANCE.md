# Provenance and notices

guest-lifter is MIT (LICENSE). Its AArch64 lifter and CPU runtime come from this chain, all MIT:

1. **LAS Recomp** (Peiikai): the original static recompiler and runtime.
   - 2026-11-20 (owner, gen-language Q2): modules/guest-lifter/glgen/{lifter,simd_c,nso}.cpp and glgen_internal.hpp (were cpp/, moved 11-22) are vendored from LASRecomp runtime/gen @3dcde482 (PR #861, MIT) with attribution in each header and cpp/NOTICE; the rest of cpp/ is our own port of guestlifter/*.py.
2. **Power Moon Recomp** branch mr1-arm64-generic, commit 9a615e1 (upstream 0.2.1 cdbe05c plus generic arm64
   commits), Power Moon Recomp contributors.
3. **port A** commit d31ef9d "Import the LAS-lineage runtime and recompiler", then port A
   contributors' changes up to v021 a2e9f9d (the LH0 import point).

The copyright lines of all three are kept in LICENSE.

## Files imported in LH0 (byte for byte from ctoad-recomp v021 a2e9f9d)
(11-25: the Python generator files named in this section, `guestlifter/` and `guestlifter/a32/`, and the Python tests
of them were deleted; glgen, their C++ port, is the generator. The rows below are kept as history.)
MANIFEST.sha256 lists each file with its sha256 and origin path. In short:
- `guestlifter/` gen.py lifter.py reglocal.py simd_c.py analyze.py nso.py coldmark.py sym.py (port A tools/)
- `include/guestlifter/` cpu.h cpu_local.h simd.h simd_fp.h (port A runtime/)
- `src/` dispatch.c fnprof.c (port A runtime/)
- `tests/oracle/` test_lift.py test_simd.py test_simd_harness.c test_harness.c x86simd/vl_difftest.py (port A tools/)

Our own MIT work inside the imported files (from the port A/port lines): the register-local lifter (reglocal.py), vl3,
guest-syms, GENCOLD (coldmark.py), the jump tables behind a run-time pointer, the Rm v0-v15 by-element fix.

## Taken in LH1 (0.1.0) from landed port commits (our own MIT work; MANIFEST names each file's origin)
- port A v021-int cc98ec6 + d6e8799: jtemu.py, gen.py jtemu path, tests/oracle/jt_oracle.py, tests/test_jtemu.py,
  the SKIP-without-Unicorn guards in test_lift.py / test_simd.py.
- port A c565f7b + 87d5f8a (vl3-llm-libsig): libsig / llm-names readers (names.py) and ranking (gen.py guest_syms).
- port D b28e459 + 1f85302: the ADR compact-table base (12-insn windows).
- port H ae360b5: the jump-table guard window 48.
- port A 4184fdb (prop/port-h/lifter-pair): lifter.py and cpu.h byte for byte, the gen.py MOD0 seed skip.
- port A v021-int 267d7b0: reglocal.py and cpu_local.h byte for byte (PREEMPT / LOOP_EDGE), gen.py --preempt.

## New in guest-lifter (lift-host plan; guest-lifter contributors)
profile.py, hooks.h, mk/guestlifter.mk, tools/*.sh, tests/mknso.py, tests/test_golden.py, tests/fixtures/ (our own
assembly), tests/golden/ (output of our fixtures), CONTRACTS.md.

## Taken from port E for the a32 frontend (r4 draft; our own MIT work)
- port E rb 7e6ff0a `tools/a32/` gen32.py lift32.py vfp32.py nso32.py guestsyms32.py -> `guestlifter/a32/`, and
  test_lift32.py -> `tests/oracle/`; `runtime/a32/` cpu32.h cpu32_state.h guest32.h crypto32.h ->
  `include/guestlifter/a32/`. Byte for byte, except gen32.py imports the shared `guestlifter/coldmark.py` (port E'
  copy is the same file) and test_lift32.py's paths + SKIP without Unicorn. Lineage: port E f5f402d "A32 frontend
  from a game's 1.0.0 bootstrap" (port A archive a32-frontend-20261109, our own code), then port E's own
  commits up to 809bd20. No third-party code: capstone (BSD-3-Clause) decodes for vfp32.py at gen time; Unicorn
  (GPL-2.0) only in the optional oracle process, as for the a64 oracle tests.
- port E gl/a32-frontend 881f14e `runtime/a32/` dispatch32.c hle32.h sjlj32.c divide32.c hle32_symbols.txt ->
  `src/a32/` (r5 draft): getenv("SCARED_*") -> ct_env, the NVN stack log left in port E (rt32_hle_trace_hook), port
  include paths; `runtime/kernel.c` rt32_svc -> `src/a32/svc32.c` (kernel_current_cpu for the A64 view); `runtime/fnprof.c`
  watch32 / memwatch -> `src/a32/fnprof32.c`; `runtime/dispatch.c` Cpu32 crash dump -> `src/dispatch.c` under
  GUESTLIFTER_A32. Our own MIT code. `tests/a32rt/`: new.
- `tests/fixtures/a32/`, `tests/mknso32.py`, `tests/test_golden32.py`, `tests/golden/a32/`: new, guest-lifter
  contributors (our own assembly, no game bytes).

## Re-implemented ideas (no code copied)
- MOD0 header-seed skip (LH1, via port A 4184fdb): idea from astral-chain-pc-recomp a7fb686e (MIT).
- DWARF EH pointer decoding in `guestlifter/analyze.py` (all DW_EH_PE formats, the `.eh_frame_hdr` version check):
  after nxrt (fedebuonco/nxrt, Unlicense) f82b856 `tools/analyze.py`, re-written; the raw `.eh_frame` walk, the
  textrel/funcrel/aligned/indirect cases and warn-and-skip are ours (prop/main/ehframe-robust).
- `tools/crash_report.py` and `docs/SYMPTOMS.md`: modelled on nxrt (fedebuonco/nxrt, Unlicense) `tools/crash_report.py`
  and `docs/SYMPTOMS.md` (2512957), written for our crash header (prop/main/crash-report).

## Third-party code vendored
- `modules/guest-lifter/glgen/third_party/capstone/`: Capstone 5.0.9 (capstone-engine/capstone tag 5.0.9, tarball sha256
  0619da31af08152600af95c481527ef6d756c0a8404fca7544a4fdf6dfc2c0f9), BSD-3-Clause (LICENSE.TXT): the core (*.c, *.h),
  include/ and arch/ARM unmodified, plus the arch/*/*Module.h headers cs.c includes; compiled into glgen with
  CAPSTONE_HAS_ARM only, for glgen a32 (glgen/a32/vfp32.cpp; the same version as the Python binding gen32.py loads).

## Third-party code used, not vendored
- capstone (BSD-3-Clause) and lz4 (BSD-2-Clause) Python packages on the gen path.
- **Unicorn (GPL-2.0)**: not on the gen path since LH1. `guestlifter/gen.py` runs the jump-table windows in
  `guestlifter/jtemu.py` (our MIT interpreter; port A v021-int cc98ec6 + d6e8799, md5 89111041). Unicorn stays only
  as an optional local test oracle (`tests/oracle/jt_oracle.py`, `test_lift.py`, `test_simd.py`, which print SKIP
  without it), never vendored into ports.

## Never in this repo
Game-derived files (dumps, generated C of a game, name tables, saves), leaked material, GPL source.

## tools/gamebuild (prop/main/gamebuild, 2026-11-18)
- Our own MIT work: rewritten as a standalone tool from port A runtime/gamebuild.c (walk/port-a/setup-20261117
  8af9176; generator log parsing, unit order, -march -> -mcpu for zig, the -g0 default). sha256.h is a fresh FIPS 180-4
  implementation.

## tools/gamebuild/glgen (glgen; prop/guest-lifter/gen-cpp P3, 2026-11-21; replaces tools/gamebuild/freeze of 11-19)
- Our own MIT work: build.sh. The binary is modules/guest-lifter/glgen (its NOTICE: parts from LASRecomp, MIT; the
  demangler glgen/third_party/llvm-demangle, LLVM, Apache-2.0 WITH LLVM-exception, patched to print GNU text) built
  with zig c++ (since 2026-12-15, proposal guest-lifter/20261215-glgen-demangler; was an Ubuntu 22.04 g++ 11 container),
  LLVM's libc++ / libc++abi / compiler_rt linked in (Apache-2.0 WITH LLVM-exception), against the system C library;
  none of the toolchain is in this repository.
