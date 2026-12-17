# The behaviour oracle (tools/oracle) and the native-reference oracle (T0, T1)

A generator change (a refactor, a speed fix such as analyse-once, a rewrite of the generator in another language) is
judged by **behaviour**, not by byte-identical output. `tools/oracle` runs generator **A** (default: this tree) and
generator **B** on the same input and compares what the results do. It is the gate for generator refactors and for a
rewrite.

```
tools/oracle insn      --lift-b L [--lift-a L] [-- idiff.py args]
tools/oracle difftest  --gen-b G [--gen-a G] [-- difftest.py args]
tools/oracle difftest32 --gen-b G [--gen-a G] [-- difftest32.py args]
tools/oracle decisions --gen-b G [--gen-a G] [--nso FILE --base ADDR --arch a64|a32 --gen-args '...']
tools/oracle module    --gen-b G [--gen-a G] --port P --site SITE [--secs 90] [--tag T] [--steps gen,build,run,compare]
tools/oracle all       --gen-b G [--lift-b L] [--ports P,Q --site SITE]
tools/oracle selftest  [--ports P,Q --site SITE]
make oracle GEN_B=G [ORACLE=all|difftest|decisions] [ORACLE_ARGS='--ports game-a,game-b --site SITE']
```
Exit 0 = pass, 1 = a difference (selftest: a layer did not behave as expected), 2 = setup error. A layer B cannot take
part in (a generator without `--decisions`) is reported SKIPPED, never PASS.

## Generators
`G` is a guest-lifter tree (its glgen, `build/glgen-cpp`, made first by `tests/glgen_tree.py`; `glgen a32` for A32), a
`.py` driver (run with `--py`), or a shell-quoted command. Every generator takes glgen's command line (`<module> <nso>
<base> <outdir> [options]`) and writes glgen's output files. A `.py` file or command learns the guest ISA from
`GL_GUEST_ARCH` (`a64` | `a32`). A generator should also take `--decisions FILE` and write the decisions schema (glgen
a64 does; glgen a32 refuses it, so a tree's A32 decisions are SKIPPED, and the A32 behaviour is difftest32's). No layer
runs the Python generator or lifter (`guestlifter/*.py`, `tools/lift_one.py`); `tests/test_oracle.sh` runs every
layer under a guard (`tests/oracle/nopy/`) that stops any process that does.
`tests/oracle/broken_gen.sh` is a deliberately broken generator (GE emitted as GT; no jump tables found) for the
self-test.

## Lifters (the lift-one protocol)
The per-instruction layer drives a **lifter**, not a generator: `L --arch a64|a32 --simd c|asm` reads `<pc> <word>`
hex lines on stdin and writes one JSON object per line: `{"pc", "word", "ok": true, "c": "<C statements>"}` (the
instruction in the struct form on `Cpu *c` / `Cpu32 *c`, falling through, pc untouched) or `{"ok": false, "why": ...}`
(branch, return, trap, unsupported). `glgen lift-one --arch A [--simd S]` serves it from glgen's lifters; any other
lifter serves the same protocol. `L` is a guest-lifter tree (its `build/glgen-cpp lift-one`), a `.py` file or a
command. `tests/oracle/broken_lift_one.py` is the broken twin (GL_BROKEN=ge-gt: GE as GT; refuse: a coverage gap).
`oracle all` takes G's own glgen lift-one when G is a tree (broken_gen.sh -> broken_lift_one.py). The harness
compiles in every form idiff builds it in `make check` (`tests/oracle/test_idiff_harness.sh`).

## T0: blocks against the CPU (tests/t0; make test-t0, in make test-native)
The lifter's per-instruction reference is an AArch64 CPU running the guest instructions natively, never another
lifter. A test unit is a straight-line block of
1-8 words (fused idioms are sequences). No Python anywhere in it.
- **Cases** (`tests/t0/t0gen.c cases N SEED`, deterministic): (a) the A64 encoding groups a block can hold (data
  processing immediate and register, loads and stores on window pointers, FP/SIMD) with random fields; the CPU is
  the validity filter (an undefined word is dropped by SIGILL, a case two CPUs run differently is dropped at the
  merge); (b) idiom templates: compare / ccmp / csel / cset with all 14 conditions (equal operands included),
  adds/adcs and subs/sbcs chains, bit-fields, fcmp / fccmp / fcsel with all conditions, scalar and vector FP on
  NaN / sNaN / denormal / inf seeds, FPCR in {0, FZ, DN, RMode x4} and written inside the block, loads/stores with
  writeback, mixed runs of up to 8 words. Branch, system, exclusive and literal forms are left to T1. Each case's
  seed gives x0-x30, sp, NZCV, v0-v31 and a 64 KiB window (t0.h; x1-x4 and sp point into the window).
- **Reference** (`tests/t0/t0native.c`, aarch64): the block's own words between an entry stub (loads every guest
  register) and a capture stub (stores them all), run natively; the result is a vector line `<case> : <changed
  fields>`. `tests/t0/record.sh` builds the runner and merges two CPUs' vectors (kept where both agree). The vectors
  are instruction facts from synthetic input, committed in `tests/t0/vectors.txt`, so G0 needs no board. Record
  again (gate G3) when t0gen changes; name the boards in the header.
- **Lifted arm**: `glgen lift-block [--simd c|asm] [--form mem|lazy] < blocks` lifts every block as one synthetic
  function through the generator's own scan + emit (`svc #0x7e5` after the block: the capture, all registers in the
  Cpu struct), `tests/t0/t0run.c` runs it on the same state and compares every register, NZCV, FPCR, FPSR, all
  of v0-v31 and the window. Arms: x86 (`--simd c`) at -O1 and -O0, aarch64 (`--simd asm` and `c`, -O1; natively or
  under qemu-aarch64), each in the mem and lazy forms. A block the lifter does not take (a runtime call before the
  capture) is a GAP (counted), anything else that differs is a FAIL.
- **Known differences**: `tests/t0/known.txt` (every arm) and `tests/t0/known-c.txt` (the --simd c arms: the C FP/SIMD path keeps
  no FPSR cumulative flags, so FPSR and a register an MRS FPSR wrote, field `fpsr-read`, are waived there), per case-name
  prefix and field, with the reason (WAIVED, counted). Constrained-unpredictable load/store forms are never generated.
- **Self-test** (in test_t0.sh, must be caught or the test fails): `--plant ge-gt` (GE emitted as GT: caught only
  through equal operands), `--plant minnm-min` (FMINNM as FMIN: caught only through a quiet-NaN input), and one
  corrupted vector.

## Layer 0: per instruction (insn), retired from make test
`tests/oracle/idiff.py` compared lifter B with **lifter A (the Python lifter)**; it is no longer run by make test
(T0 replaces it; gen.py is not an oracle). It stays for local use only:
`tests/oracle/idiff.py --arch a64|a32 --lift-b L` (oracle insn runs both arches): words sampled from our own fixtures
and random words per instruction class (a64: the four op0 groups; a32: tests/oracle/a32enc.py), capstone as the
validity filter (an undecodable word is skipped; a32 UNPREDICTABLE forms too). Every word lifter A takes as a
fall-through instruction without a runtime call is compiled once as A's C and once as B's C into one harness per host
(tests/oracle/idiff_harness.c; x86 with `--simd c`, aarch64 with `asm`, `a64c` = aarch64 with `c`) and both run on the
same seeded state (registers, NZCV, FPCR / FPSCR from {0, FZ, DN, RMode}, V / D registers, a 64 KB window). Any field,
memory or crash-status difference is a FAIL; a word A lifts and B refuses is a coverage gap (listed; FAIL with
`--strict`); a B body that does not compile is a FAIL for that word (found from the compiler's line numbers). Lifter A
is the reference: the Unicorn checks of the Python lifter itself stay local (tests/oracle/test_lift*.py).

## Layer 1: per function (difftest)
T1 (make test): `difftest.py --oracle native --gen-a build/glgen-cpp`: every lifted arm, the struct forms and the
BROKEN arms included, is checked against `a64-native` (the real CPU through src/nce; qemu-aarch64 on x86 as a
black-box second opinion), never against another lifted form; the `X~B` twins are not used there. Below: the
generator-B (behaviour oracle) form, for generator refactors.
`tests/difftest/difftest.py --gen-b G` gives every expect=pass lifted arm X a twin `X~B` lifted by B with the same
options, compared with X field by field (dead set empty; `--ab-dead arm` uses X's own dead set, for a rewrite that may
leave different dead state), and `X~B@R`, B checked against X's own reference R under X's dead set. On aarch64 (or a
board through `DT_RUNNER_A64`) the `@native` arms make the real CPU the reference of B as well. `--ab-only` keeps only
the twins and what they need. `oracle difftest` runs it that way; extra difftest arguments go after `--` (e.g.
`--arms ...`, `--cases N`, `--nso <module> --gen-extra '--limit 2000'` for real game code, local only).

## Layer 1b: A32 per function (difftest32)
`tests/difftest/difftest32.py` (`make difftest32`, in `make test`): the A32 fixtures (tests/fixtures/a32: a02_difftest's
dt_* functions and the self-contained a01_core ones) lifted by gen32.py and run on seeded states against the module's
own code on an AArch32 CPU: `tests/difftest/harness32n.c` is a freestanding armv7 program (raw syscalls, no 32-bit
libraries), run natively on aarch64 (32-bit EL0) or armv7, under qemu-arm, or on a board with
`DT_RUNNER_ARM=tests/difftest/remote-run.sh DT_REMOTE=root@board` (and `DT_RUNNER_A64` for the aarch64 lifted arm).
Arms: arm-native (reference), x86-a32, a64-a32, a64-a32@x86 (cross-host), x86-a32-BROKEN-ge-gt (must be caught);
`--gen-b G` adds `X~B` and `X~B@arm-native`. Compared after a return: r0-r14, NZCV, GE, Q, FPSCR bits 31-27, d0-d31 and
the window hash. A timeout, or a fault on one side only against the CPU or across hosts (alignment, a wild pointer
in another address map), is inconclusive. Known lifted-vs-CPU differences are listed in WAIVE (fields per function,
with the reason; printed as WAIVED with a count). Today: AArch32 NEON float ops flush denormal inputs to zero
(standard FPSCR) and the lifted form does not (dt_neon vmul.f32).

## Layer 2: analysis decisions
Behaviour the difftest cannot see: a function boundary that moved, a jump table that was not found (the code falls
back to `rt_dispatch` and still works, only slower), a function that left the register-local form, a different
hot/cold split. `gen.py --decisions FILE` / `gen32.py --decisions FILE` dump them as JSON (functions and their ends,
the emitted list, ABI entries, jump tables, jump-table suspects, HLE, non-ABI set, register-local and V-local sets,
IPA masks, cold set, hot set; stats informational). The lifted output is unchanged by the option.
`tools/oracle_decisions.py A.json B.json` (or `--dirs DIR_A DIR_B`) compares them as sets and maps: order,
indentation and number formatting never count; each differing category lists its first additions, removals and
changes with the function of A that holds the address. `oracle decisions` runs both generators on every fixture
(tests/fixtures f*/d* A64 under three option sets, a*.s A32), or on one module with `--nso`.

## Layer 3: whole module (a port)
`oracle module` regenerates a port with each generator through the port's own `make gen`, with `GUESTLIFTER_PY`
replaced by a shim (written into the work folder) that sends `gen.py` / `gen32.py` calls to the generator and adds
`--decisions`. Then, per port:
1. decisions of every game module compared (`dec-A`, `dec-B`);
2. generated code: identical or the number of differing files (informational);
3. the game built once per arm and run three times: A, B and a second A run (A2, the noise floor);
4. traces: the deterministic SVC classes (memory, handle life cycle, thread create/start, GetInfo except id 11) and
   every IPC (service, command), per guest thread in order of first appearance, compared over the shorter run.
   For a core/rt port the record is `NXGLUE_DEBUG_LOG=trace_svc=<path>` and `core/rt tools/trace_replay B` is also run
   (strict, every SVC: informational, it differs between two runs of one build); for a port on its own runtime the
   text trace (`[svc]` lines, one sequence) is used. **B passes when it diverges on no more threads than A2 does**
   (and at least `--min-events` events compare equal);
5. frames at the same frame numbers: mean absolute 8x8-block luma difference A~B, limit max(`--frame-floor`,
   2 x A~A2). Each run must end rc 0 with 0 FATAL.
Work folder `<port tree>/oracle-work/<tag>/` (gen-A, gen-B, dec-*, bin-*, run-A, run-B, run-A2, logs). Game code,
traces and frames hold the user's game data: never commit them.

### The site script
The machine-specific part (where the port trees, game files and libraries are; how a build slot and a game run are
started) is a local script, never committed:
```
site.sh <port> info                        prints tree=<port tree> arch=a64|a32 trace=rt|text py=<python with
                                           capstone + lz4> trace_replay=<core/rt tools/trace_replay> (key=value lines)
site.sh <port> gen <gendir> <shim>         `make gen` in the tree with GEN=<gendir> GUESTLIFTER_PY=<shim>; the
                                           generator paths to copy into a build slot are in $ORACLE_SYNC
site.sh <port> build <gendir> <bindir>     the game (executable + game library) from <gendir> into <bindir>
site.sh <port> run <bindir> <rundir> <s>   one headless run of <s> seconds, audio off, scratch saves; writes
                                           <rundir>/result.txt (rc=, fatal=, frames=), run.log, frames/*.png and
                                           trace.bin (trace=rt) or trace.txt (trace=text). All runs of one work
                                           folder on one machine (frames are compared).
```
Keep `<gendir>`, `<bindir>` and `<rundir>` inside the port tree (they are under `oracle-work/`), so a remote build slot
copies them back.

## Self-test
`tools/oracle selftest` runs A vs A (must pass) and A vs `tests/oracle/broken_gen.sh` (must fail) on every layer
(with `--ports/--site`, the module layer too, reusing the A vs A arm A builds and runs). `make test` runs
`tests/test_oracle.sh`: the same for the decisions layer and a small difftest, plus the diff tool's own
format-insensitivity check.

## Port gate (tier ORACLE)
The project's proposal gate (kept outside this repository), tier ORACLE, runs `oracle all` with A = main's guest-lifter dir and B = the
branch's in one build slot job (system python3 with capstone + lz4 from `GATE_ORACLE_PYPATH`, synced; the job fails
naming what the box lacks, e.g. qemu-user); `--oracle-ports P,Q --oracle-site S` adds the whole-module layer per port.
PASS = every layer PASS (SKIPPED counts as FAIL). The gate notes when guest-lifter is touched without the tier.

## Licences
No Unicorn in any layer (the per-instruction Unicorn tests in tests/oracle stay local-only and separate). The aarch64
reference is the real CPU.
