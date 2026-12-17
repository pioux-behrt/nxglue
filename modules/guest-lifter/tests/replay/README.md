# tests/replay: native-vs-lifted replay of captured guest calls

The per-function yardstick for lifter work (lifter stage S3, step S3.0). It times real guest calls, captured from a
running port, in the port's own lifted game library and natively on the same CPU. Frame-level A/Bs cannot see gains of
a few percent of guest time; this harness can, on fixed work.

Nothing here runs in `make test` except `build.sh --check` (from `tests/test_dispatch_ic.sh`): it builds the harness
for the host and fails when the dispatch sections it takes from `rt/dispatch_impl.h` move or stop compiling.

## Inputs (all local, never in this tree)
- **Captures**: one case file per call (`NVLCAP1`: entry Cpu, module data segments, every page the call touched with
  its pre-call content and pre/post hashes, the HLE / SVC results it got, the post Cpu) and one `static.img`
  (`NVLSTAT1`: the module images). They are game memory: game-derived, kept next to the port's run data. The capture
  patch (a hook in the fnprof entry path that forks at a target function's entry) lives on a bench branch, not here; it is
  only needed to make new captures.
- **Game library**: the port's `<code>_game.so` for the arch, from the baseline cache (name its sha256 with every figure).
  `NVL_TABLES` names its tables entry when it is not `<file name without .so>_tables`.
- **Port stand-ins** (`build.sh STUBS=<file.c>`): what the game library imports and the harness does not define (the
  port's instruction-patch hooks, HLE functions imported by name). A stand-in that must not be reached calls
  `nvl_divergence()`. Local, per port.
- **Weights**: `fnprof.txt` (`<addr> <calls>` over the capture window) and the target list with its time shares.

## Build
    tests/replay/build.sh <out> STUBS=<stand-ins.c>          # host arch, CC=clang by default
    NVL_ARCH=aarch64 CC="<cross cc>" tests/replay/build.sh <out> STUBS=...
The L arm's indirect calls go through the runtime's own dispatch: `build.sh` compiles `rt/dispatch_impl.h`'s lookup
and its `// Indirect calls and jumps` .. `// ---- inline cache (end)` part into the harness (table, inline caches,
`rt_hle_call`, `dispatch_miss`, `rt_dispatch`). The core's reboot point and core gate are one atomic load each.

## Run
    nvl_replay <game.so> <static.img> <case.bin>...        # NVL_REPS=31 NVL_EXTRA=1, pinned: taskset -c <core>
- aarch64: arms L (lifted), N (native through rt/nce), D (native, HLE entries as direct host
  leaves). x86_64: L only (a fixed-work leg on x86 boxes). User-mode PMU cycles and instructions per call,
  `NVL_EXTRA=1` three more events (aarch64 default LD_SPEC / ST_SPEC / BR_RETIRED; x86 needs `NVL_EXTRA_RAW=a,b,c`).
- Every run is checked: the lifted reference run against the capture's post hashes, N and D against the lifted
  reference above the final SP; the `*_ok` columns count passing reps.
- Board rules apply: devlock, the CPU governor and clock read live and written to the run header, the over-clock
  disclosed, no `[run-ident]` line (not a port run: figures are hash-checked by the game library's sha256).
- `NVL_TRACE=1` (aarch64): no timing; one single-stepped lifted run per case (ptrace from a parent), each executed load
  and store classed (Cpu block, the gate word, host stack, runtime / host data, guest stack, other guest memory) and
  charged to a call edge (`nvl_trace.inc` says how). `NVL_TRACE_PAIRS=1` counts a pair as two accesses.

## Reading
- `agg.sh <run.tsv> <fnprof.txt> <targets.tsv>`: per-function medians, call-weighted and time-share-weighted L/N.
- `cls.sh <run.tsv> <fnprof.txt>`: lifted - native per frame by class (instructions, loads, stores, branches).
- `attr.sh <trace.tsv> <run.tsv> <fnprof.txt> [names.tsv] [leaf_max]`: the S3.0 attribution: share of the lifted-only
  loads/stores at direct calls into spliceable leaves (i), at other direct calls (ii), at indirect calls (iv), at the
  replayed function's own entry (root), and the guest-stack accesses (iii).

Trees are inclusive and calls/frame counts every call (a recursive function counts each level), so one deep tree can
dominate the call-weighted totals: report the shares with and without it.
