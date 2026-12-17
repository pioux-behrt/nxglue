# Changes

Versioning: patch = no generated-C change for any profile; minor = generated C changes (the entry names the
expected regen diff class per port, tools/regen-diff.sh); major = GUESTLIFTER_ABI (Cpu layout / hooks).

## Unreleased
- glgen's own demangler (proposal guest-lifter/20261215-glgen-demangler; patch: no generated-C change for any profile):
  `glgen/demangle.cpp` + `glgen/third_party/llvm-demangle` (LLVM's Itanium demangler, Apache-2.0 WITH LLVM-exception,
  patched to print GNU c++filt text; the README there lists every change) replace libstdc++'s `abi::__cxa_demangle` (A64) and the
  host c++filt / llvm-cxxfilt that A32 `--guest-syms` piped names through, so glgen builds with any C++ runtime and
  needs no host tool (the `__GLIBCXX__` #error and A32's popen are gone). A32 demangled text is now the same on every host:
  generic lambdas print `{lambda(auto...)#1}` as A64 always did (the host c++filt of binutils 2.42 printed
  `{lambda((auto:1)...)#1}`; jetons main: 9 C comment lines and 9 guest_syms text cells change, no C name or code). Census: 141,388 names of the ports' symbol
  lists and 72,687 C++ names of a Debian /usr/lib, 0 differences against the GNU text. `glgen/build.sh <arch> <out>
  [linux|windows|android]` builds with zig c++ (libc++ static; linux glibc 2.35 floor as before, x86_64-windows-gnu,
  aarch64-linux-android.30; the Ubuntu container is gone), `make glgen GLGEN_OS=...`. New: `tests/test_demangle.sh` (in
  make test-native), `tools/glgen-demangle-census.sh` (the census G0 row on the build box; the name lists stay local).
  GAMELIB_ID changes for every port (glgen's sources changed; the demangler headers are hashed too).
- gamebuild on every OS (windows-android plan P3, CONTRACTS r7; patch: no generated-C change): fork / execvp / flock /
  prctl / signals moved into its own OS file (tools/gamebuild/gbos.h + gbos_posix.c / gbos_win.c; the tool still links
  no library). Progress goes over a pipe named on the command line, `--progress <name>` (POSIX FIFO, Windows named
  pipe); the fd-number option is gone (cut over with the sys-host setup engine and the core binder). builder.sh makes a
  kit per OS (linux / windows: zig.zip + gamebuild.exe / android: + the NDK sysroot; an `*-android` target links
  -dynamic against it via ZIG_LIBC); fetch-zig pins the Windows-host zig. cpuprobe documents its per-OS paths (CPUID on
  Windows x86_64, getauxval on Android). `make xos-win` also compiles gamebuild for x86_64 / aarch64 Windows and
  Android (tools/gamebuild/xos.sh). A jump over zig_board's initialiser (clang -Wsometimes-uninitialized) is fixed.
- One runtime for A64 and A32 units (prop/guest-lifter/one-binary, CONTRACTS r21, owner 12-13; major: GUESTLIFTER_ABI 3,
  no generated-C change for any profile): the implementing file is guest-kind neutral (A64 runtime + the rt/a32 layer in
  one object, refuses GUESTLIFTER_A32), so an app links A64 and A32 units into one executable (the app's second
  A32 executable is gone). The A32 layer's colliding names get their own: `hle32_slot_name`, `hle32_alloc` (HLE32_HEAP),
  `GameLibTables32` / `gamelib32_tables()`, `GUEST32_*` / `HLE32_*`; the A64 dispatcher's 37 globals exist once. The
  running kind is noted at the first A32 bind (`rt_fatal_trace`, `fnprof_hit` pick their view by it).
  `GUESTLIFTER_RT_CFLAGS` is one value for every kind; A32 port code adds `GUESTLIFTER_A32_CFLAGS`. contract-check32 is
  deleted (contract-check covers both). GAMELIB_ID changes for every port (gamelib_entry.c and the CPU headers changed).
- Replay harness in tree (prop/guest-lifter/s3-s3.0, lifter S3.0; patch: tests and docs only, no generated-C change):
  `tests/replay/` replays captured guest calls in the port's lifted game library and natively (aarch64: L / N / D arms;
  x86_64: L only) with user-mode PMU counters per call, and `NVL_TRACE=1` charges every lifted load/store to a call
  edge (single-stepped). The L arm's dispatch is the runtime's own code (build.sh compiles rt/dispatch_impl.h's
  sections), not a copy. Captures, game libraries and port stand-ins stay local. `tests/test_dispatch_ic.sh` runs
  `build.sh --check`.
- Block IR for the register-local analyses (prop/guest-lifter/s3-s3.1, lifter stage S3.1,
  research/lifter-s3-plan-20261211.md; patch: no generated-C change for any profile, GUESTLIFTER_ABI unchanged): glgen
  builds each function once as blocks (new glgen/ir/func.hpp `Func`: per-instruction effects, blocks with their own pc
  that end at every branch, call and SVC, successor / predecessor edges, block use/def; glgen/ir/cfg.cpp builds it,
  glgen/ir/live.cpp holds the passes at block granularity: dirty_in, the nonabi questions, liveness). The nonabi pass,
  the IPA masks, the regcall plan and rl_emit read that one Func; reglocal's per-instruction `F` and the IPA's
  `Summary` (per-instruction lists) are deleted, and the IR holds no C text (rl_emit lifts each printed instruction
  again). Generated C, ipa_masks.tsv, --decisions and the regcall plan are byte-identical to main (tools/glgen-corpus.sh,
  every fixture form and 34 port modules, both host forms). Tests: glgen_unit test_block_ir.
- Guest setjmp / longjmp on A64 (prop/guest-lifter/a64-setjmp, CONTRACTS r20; minor: generated C changes only in
  functions that call setjmp, GUESTLIFTER_ABI unchanged): a guest longjmp back to a setjmp in lifted code used to stop
  with `FATAL: no function at <setjmp return address>` (first case: the SDK's JPEG decoder's error exit). glgen follows
  every direct call to a function named setjmp with a site record and a host setjmp in the caller's frame (rt_sj_begin;
  the locals form also snapshots x19-x29, sp, v8-v15), and the dispatcher's miss path host-longjmps there (rt_sj_catch,
  new rt/sjlj_impl.h). Regen diff class: ports whose modules call setjmp (the SDK module of jd1 builds: JpegDecoder
  Decode / DecodeWithPreconfiguredDecoder and other libjpeg-style callers). Tests: difftest fixture d11_sjlj, self-test
  arm x86-BROKEN-sj-snap.
- gamebuild code facts (prop/sys-host/installer-details, owner 12-10; patch: no generated-C change): two new progress
  lines (CONTRACTS r7): `isa triple= cpu=` once (the CPU words as the compiler gets them) and `code module= mod_in=
  mod_out= mod_units= out=` (the module compiling now, its NSO text size, its objects so far, all objects so far).
  Readers that ignore unknown events see no change. Tests: test_gamebuild.sh protocol checks.
- Python generator delete, part 2 (prop/multi/py-gen-delete; patch: no generated-C change, GAMELIB_ID unchanged):
  `guestlifter/` is gone (gen.py and its modules, profile.py, modalias.py, patchdata.py, a32/lift32.py, vfp32.py),
  with `tests/stubs/game_patches.py`, `tools/lift_one.py`, `tools/crash_report.py` and the tests of the Python modules
  (test_names, test_sym, test_ehframe, test_hottext, test_modalias, test_crash_report, tests/oracle/test_lift*.py,
  test_simd.py, jt_oracle.py, broken_lift_one.py, x86simd/vl_difftest.py). glgen is the only generator:
  GUESTLIFTER_GENERATOR=py is an error, GUESTLIFTER_PY is gone. Lost until glgen has them (owner item
  py-gen-delete-features; prototypes: research/py-only-features-ab-20261125.md): EXEC=native (--nce-table: mk refuses
  it at gen time; difftest's NCE arms run only with --nce and a generator that has it, so make test runs the
  difftest against lifted references, not --oracle native), --hot-list, --libsig-names / --llm-names, and the
  oracle insn layer's lift-one lifter (tools/oracle insn is SKIPPED without --lift-a; T0 is the per-instruction
  oracle). tools/oracle and difftest.py run a tree's glgen. The Python left in tools/guest-lifter is test drivers
  that import no generator code. tools/check-no-python.sh is strict by default (gen-cpp P5; --report for surveys).
- Python generator delete, part 1 (prop/multi/py-gen-delete; patch: no generated-C change, GAMELIB_ID unchanged):
  the A32 Python frontend is deleted (`guestlifter/a32/gen32.py`, `guestsyms32.py`, `nso32.py`; `glgen a32` is the
  only A32 generator, as it has been the default since gen-cpp P4). The gen.py comparison scripts went with it
  (`tools/gen-cpp-cmp.sh`, `gen-cpp-cmp32.sh`, `gen-cpp-liftdump.py`, `gen-cpp-liftdump32.py`, `gen-cpp-patchgen.py`,
  `tests/test_golden.py`); the demangler check is kept as `tools/glgen-demangle-check.sh` (make glgen-demangle). Tests
  moved to glgen: profile-test compares `glgen profile` with recorded answers (tests/profiles/profile-expect.txt,
  taken from profile.py while both agreed) instead of running profile.py; test_golden32.py, difftest32.py and
  tests/oracle/broken_gen.py run glgen (a32); test_coldcc asks `glgen profile`. mk: GUESTLIFTER_GENERATOR=py with
  arch = a32 is an error. tools/gamebuild drops its `.py` generator-script check.
- hle-keep key (r18, REQ froid-keep-skeleton; no generated-C change for any profile without the key; froid's C is the same
  as with its old `GL_GENARGS += --hle-keep` line): profile key `hle_keep` (PROFILE_REV 10), `--hle-keep` repeatable
  (joined), mk/guestlifter.mk + mk/gamebuild.mk + tools/gamebuild pass it; the kit path check covers genargs.
- port-units (r17, ports-in-monorepo U1; no generated-C change): `hle_impl_rows` / `hle32_impl_rows` (the selected
  port unit's own HLE rows, looked up first) and `gl_module_alias_set` (module aliases at run time; the compile-time
  `-DGUESTLIFTER_ALIASES` is gone, mk output `GUESTLIFTER_ALIAS_PAIRS`).
- glgen-flags-reg (SHAPE glgen-flags-reg, REQ rpg-asm-flags-x16; generated C changes only for asm batches with 8 or 9 operands
  and NZCV: ctoad-v2 and estoc aarch64 trees byte-identical): both asm-batch emitters (struct form emit_asm_batch, register-local
  asm_batch) take the NZCV temp from one helper, asm_flags_reg: x16 when no batch operand (guest register or constant) is mapped
  to x16, else x8 (never in SCRATCH). Before, the register-local form bound fl and g16 both to x16 (clang: "multiple outputs to
  hard register: x16") and the struct form loaded the flags word over the 8th operand's value. Operand cap and batch splits
  unchanged. Tests: glgen_unit asmflags (both forms, 7/8/9 operands + a constant operand; 7 = main's text), fixture
  f14_asm_flags_x16 (goldens, test_glgen asmflags: struct + register-local, clang -c aarch64), fn-difftest native oracle.
- one home (lib-rename S2L F8 part 3, s2l-t3b 12-07; patch: no generated-C change): the lifter moves from tools/guest-lifter to
  modules/guest-lifter, next to its glgen/ (glgen-home 11-22), by git mv with bytes unchanged apart from the paths: Makefile
  GLGEN_DIR, mk/guestlifter.mk GUESTLIFTER_GLGEN_DIR, glgen-local.sh, glgen-shipped.sh, vendor.sh, tools/gamebuild/glgen/build.sh and
  test_mk.sh now take glgen/ of the lifter dir (as in an SDK bundle); MANIFEST.sha256 glgen rows read glgen/<f>. The SDK bundle layout
  is unchanged (<sdk>/tools/guest-lifter, include/guestlifter, tools/glgen). Library users: mk/nxglue.mk GUESTLIFTER_DIR +
  NXGLUE_DIR_guest-lifter, core/port + core/rt GL, tools/sdk, tools/check.sh and the other library tools.

- sdkbind-mk (2026-12-06; patch: no generated-C change): mk/sdkbind.mk, the port-side wiring of profile `sdk_bind` (CONTRACTS r19): runs the bundle sdkbind in `make gen`, builds the plan object; shipped as mk/sdkbind.mk in the bundle. test: tools/sdkbind/tests/test_mk.sh.
- zig-pack (owner 12-05; patch: no generated-C change): builder.sh ships the slimmed zig as `zig.tar.xz` (xz -9e, reproducible tar;
  BUILDER_ZIG=dir keeps `zig/`); tools/gamebuild unpacks it into `<work>/zig` at build start (resume keeps it; deleted with the
  work folder) and keys the compiler identity by the archive. Builder folder ~240 MB -> ~60 MB per arch. test_gamebuild: 5 checks.
- zig-store (owner 12-05 "as recommended"; patch: no generated-C change): tools/gamebuild unpacks the packed zig ONCE per machine
  into a shared per-user store (`--toolchains`, `NXGLUE_DEBUG_TEST=gamebuild.toolchains`; boards: no store (see zig-boards), Linux
  `~/.local/share/nxglue/toolchains`), keyed by zig version + archive sha256, flock-safe for two ports starting at once, atomic
  (temp dir + rename), refs per data folder, prune of entries no installed port uses; falls back to the work-folder unpack.
  Every port still ships its own zig.tar.xz (offline installs; no download). test_gamebuild: 6 checks.
- zig-boards (owner 12-06 "as today"; patch: no generated-C change): a builder folder named `.nxbuilder` (boards) gets NO shared store: each
  build unpacks its packed zig into its work folder and deletes it at the end (success, failure or stop); a `.nxbuilder/toolchains`
  store made by zig-store is removed (only its own entries). Desktops keep the store. test_gamebuild: 2 checks.
- regcall stage A, the analysis (prop/guest-lifter/regcall; patch: no generated-C change for any profile, `--regcall off` is the
  default and `--regcall plan` writes the same tree). glgen `--regcall plan` (needs --regs lazy|strict) prints the register-call
  plan of research/lift-regcall-20261202.md 10 and, with --decisions, adds `regcall` rows (entry -> state, argument mask A, result
  demand RD, exact and trust masks, forced) and `regcall_wide_ind`: eligibility by the tail rule (indirect br, tail out of the text
  or to a non-local or demoted function; T2 counted), exact (IPA R) and trust (R_P: an unknown callee reads only what it was
  given; owner 12-02 target) argument masks, the RD result demand (least fixpoint, intersected with the callee's may-write set),
  WIDE_IND, the call graph by callee class, and the Cpu traffic per v2 entry. `--regcall-abi trust|exact`, `--regcall-exact FILE`
  (guest entries that keep exact masks: the port's local opt-out list), `--regcall-only/-skip FILE` (bisect), `--regcall-weights
  FILE` (fnprof counts, stats only). `--regcall c|check` (emission) are refused until stage B. Unit case `regcall` (glgen-unit now
  links reglocal.cpp).
- Jump tables: FP/SIMD instructions between the cmp and its b.hi/b.hs guard no longer stop the table scan with --simd asm
  (prop/guest-lifter/jt-guard-asm; minor: generated C changes for a64 builds only, --simd c output is unchanged). The scan asked
  for Kind::op there, and with --simd asm those instructions are Kind::asm_: the a64 lift lost tables the x86 lift resolves and
  the br became a tail call out of the function (GL_IC_TAIL), fatal "no function at <label>" when taken. One game (720 MB main):
  23 + 3 tables (main + sdk) now resolve as on x86 (1974 / 1006 switches in both forms). Fixture f13_jt_guard_fp.
- Behaviour oracle on glgen, no Python generator (prop/guest-lifter/oracle-fix; patch: no generated-C change for any profile,
  no ABI). tools/oracle, tests/difftest/difftest.py / difftest32.py and tests/oracle/idiff.py run a tree's glgen
  (tests/glgen_tree.py: `make build/glgen-cpp` in that tree first; no Python fallback), so the gate's ORACLE tier is no longer
  stopped by the build slot's no-Python rule. New `glgen lift-one --arch a64|a32 [--simd c|asm]` serves the insn layer's
  lift-one protocol (was tools/lift_one.py); a tree without it has its insn layer SKIPPED. tests/oracle/broken_gen.sh (shell,
  replaces broken_gen.py) wraps glgen. glgen a32 has no --decisions: A32 decisions are SKIPPED (difftest32 covers A32).
  idiff_harness.c: the per-site IC stand-ins per arch (I4 broke both builds); make check compiles the harness in every form
  (tests/oracle/test_idiff_harness.sh). tests/test_oracle.sh runs every layer under a no-Python guard (tests/oracle/nopy) and
  adds the insn layer. test_golden32.py runs glgen a32; a01_core goldens re-blessed (GL_IC32_CALL, the I4 site cache).
- Default chunk cuts = stable (prop/guest-lifter/cuts-default, owner 11-30 stable-cuts-default "as recommended"; minor: generated C
  file layout changes for every profile, the function text and order are identical, no ABI). glgen now defaults to --cuts stable;
  --cuts size keeps the old size-only layout (fallback). Regen class: file layout only (about 65% more, smaller chunk files;
  chunk files changed by content per size-changing toggle: mean 4.6 / max 22 before, 1.0 / max 2 after). Gate cuts-r2 (flag on)
  passed G1+G2 for ctoad, grelot, bloc on x86 + arm64.
- Stable chunk cuts (prop/guest-lifter/stable-cuts, owner 11-30; patch: default `--cuts size` = no generated-C change for any
  profile; regen class: file layout only, the function text and order are identical). glgen `--cuts stable` also ends a chunk
  before a function whose entry address hashes to 0 mod 128 once the chunk holds chunk-bytes/4 of C (--chunk, --chunk-bytes,
  --big-fn still apply). Cuts depend on addresses only (no stored table), so a patch or lowering change that resizes one function
  moves the cuts of its own chunk until the next hash cut. ctoad main a64, 11 size-changing toggles: chunk files changed by content
  mean 4.6 (max 22) with size cuts, 1.0 (max 2) with stable cuts. File names stay _NNN: a change that adds or removes a chunk renumbers
  later names (content keys, gamebuild, are unaffected). tests/test_glgen.sh: cuts cases.
- Per-site indirect-branch caches (I4, prop/guest-lifter/i4-dispatch-cache; minor: generated C changes, CONTRACTS r17,
  ABI unchanged). Every BR / BLR on a register (A32: BX / BLX, both outside jump-table switches) gets a static word
  pointing at a {guest pc, function} entry; a hit calls the function from the site (one indirect call the host predicts
  per site, instead of rt_dispatch's one shared jump), a miss asks rt_ic_miss, which resolves exactly as rt_dispatch does
  (table, then overrides / lifted lookup; HLE slots with a host function as entries calling rt_hle_call / hle32_call) and
  refills the site; whatever it does not cache (table off, unimplemented HLE, no function) comes back as rt_ic_none =
  rt_dispatch's own path. Entries are built at dispatch_init before guest threads run and never change while they do,
  so a site's one-word load can never pair a pc with another target's function; dispatch_init with another module map
  turns the old entries into misses (pc ~0). A site refills at most 15 times (megamorphic sites stop writing). The
  table now holds entry pointers (rt_dispatch: one more dependent load). <PREFIX>_DISPATCH_IC=0 turns the caches off
  (A/B). tests/test_dispatch_ic.sh (in `make check`, so G0): hit / miss / no entry / cap / invalidate / 4+4 threads,
  A64 + A32, x86-64 and aarch64 (qemu). Regen class per port: register BR/BLR/BX/BLX lines only.
- Relaxed FZ (prop/guest-lifter/fp-relaxed-fz, owner 11-29; minor for fp_exact = relaxed / fp_exact_list profiles only:
  their generated C gains `GL_FPCR_HOST(c->fpcr);` after each guest MSR FPCR; exact profiles: no generated-C change).
  Under relaxed the guest FPCR.FZ is the host's own flush-to-zero instead of being ignored: cpu.h rt_host_fz sets
  MXCSR.FTZ+DAZ (x86-64) / host FPCR.FZ (AArch64 C path) from FPCR.FZ, only when it changes, at each guest MSR FPCR of
  a module with relaxed functions and at thread start (x86-64 rt_set_fpcr(0) now clears it; it was a no-op). Never per
  op: relaxed functions keep their bare host op (generation-time fold unchanged). Exact functions give the same bits
  with the host flush on (they flush in software first). The relaxed cold fix-up path (FMULX/FRECPS/FRSQRTS special
  cases) sees the flushed operands. Relaxed functions still assume RMode RN (warn now names RMode only). Inexact only
  at the denormal edge: a result x86 rounds up to the smallest normal stays there, FMIN/FMAX(NM) may return the
  unflushed denormal operand, host code called from a guest thread with FZ set runs with FTZ/DAZ.
  tests/fpcr/t_fpcr_rx.c (test_fpcr.sh, so make check / G0): host bits, t_fpcr's whole exact run with the host flush
  on, relaxed FZ against slow_x (x86-64 -O1/-O2, AArch64 under qemu).
- FPCR.FZ inline (prop/guest-lifter/fpcr-fast; patch: no generated-C change, the lowering headers change). With the
  guest FPCR.FZ set and RMode RN, op/vop (every FP data-processing op, scalar and vector) and FCVT d->s no longer go
  through slow_x / vslow_x with libm fegetround + 2x fesetround per op: inputs are flushed inline (a denormal becomes
  a zero of its sign), the host computes in RN, a nonzero result below the smallest normal is flushed inline, and only
  a result at exactly the smallest normal (it may have rounded up from a tiny value; ARM detects tininess before
  rounding) still runs slow_x. Bit-identical to slow_x. The host MXCSR / FPCR is never changed on this path (host code
  called from guest code keeps IEEE denormals). RMode != RN keeps the slow paths, which now switch the host mode inline
  (MXCSR.RC on x86-64, FPCR.RMode on AArch64; libm fenv elsewhere) instead of calling libm. tests/fpcr/test_fpcr.sh
  (make check, so G0): every op x FZ/DN/RMode, single/double, scalar/vector against slow_x, the RMode switch against
  libm, x86-64 -O1/-O2 and AArch64 under qemu.
- Sampling profiler (design L2, prop/guest-lifter/pmu-sampler; patch: no generated-C change). rt/sampler_impl.h,
  part of the header-only runtime. Env only, in the runtime's own GL_ namespace (like GL_FP_COUNT_OUT; no port <PFX>_
  knob, no settings row: a menu toggle comes later through the gfx-host settings/menu work). GL_PROF_SAMPLE=1 (whole
  run) or <from>:<to> (presented frames) samples every host thread that runs guest code (the gate list) with
  perf_event_open on the hardware cycle counter (GL_PROF_SAMPLE_PERIOD, default 2000000), or a thread CPU-time timer
  (GL_PROF_SAMPLE_HZ, kernel-tick resolution) when perf events are blocked; GL_PROF_SAMPLE_MODE=auto|perf|timer.
  SIGPROF writes the host PC into the thread's lock-free ring, a drain thread folds the rings into a PC table, the
  report resolves PCs through each loaded object's own ELF symbol table (the game library's f_<guest addr> functions:
  built with it, never committed) and writes GL_PROF_SAMPLE_OUT (default build/profsample.txt: share, samples,
  function) + <out>.raw (object, offset, samples). The report is rewritten every GL_PROF_SAMPLE_EVERY seconds (default
  5, 0 = off; written aside and renamed, so never half a file) while recording, and at exit, so a bench that ends the
  game still leaves one; [prof] log lines (top 10) at exit. Off by default; off costs one flag test when a thread first
  runs guest code. tests/sampler/test_sampler.sh: ring, table, symbol resolve, merge; the periodic report of an ended
  run (`make check` runs this part, so G0 does); live timer and perf legs in `make test` (perf SKIPs where blocked). Maps: one range per /proc/self/maps line; device and anonymous mappings are rows of their own, symbols only for executable file lines (a /dev/dri mapping used to swallow the guest object); unit test with a synthetic maps file.
- LSE check for lifted code (X5, prop/guest-lifter/lse-lifted; patch: tests only). tests/test_lse.sh compiles the
  atomics lifted code uses (cpu.h exclusives, CAS, CASP, the R6 fused forms) for aarch64 with the support-floor flags
  (CP_FLOOR_A64_CFLAGS / _ZIGFLAGS = GUESTLIFTER_GENARCH) and fails on any __aarch64_* outline-atomics call; the generic
  build must still show them.
- R6 default ON (prop/guest-lifter/excl-idiom-default; owner item lift-relax-excl answered yes 11-27; a default change for
  every AArch64 port, regen class: matched LDXR/STXR loops regenerate as `__atomic_fetch_<op>` / exchange, nothing else
  changes). mk EXCL now defaults to idiom for arch = a64 (a32 stays exact; glgen own `--excl` default stays exact: the
  mk policy layer picks it). A port that wants the CAS loops sets `EXCL=exact` (its Makefile or the command line); the
  exact path is unchanged. Registers and memory are exact on every T1 case; only excl_addr / excl_val differ and they are
  dead after a matched loop.
- Exclusive loops as host atomics (R6, prop/guest-lifter/excl-idiom; a relaxation, default exact: no generated-C
  change). glgen `--excl idiom` (mk EXCL=idiom): an LDXR(B/H)/LDAXR .. OP .. STXR/STLXR .. CBNZ retry loop (OP = ADD/SUB
  imm or shifted reg, AND/ORR/EOR imm or shifted reg, no flags; or a plain swap) in a function without jump tables or
  patches and with no label inside the loop becomes one SEQ_CST host atomic (__atomic_fetch_<op> / exchange); the
  registers end as the loop leaves them, excl_addr / excl_val are not updated (the key's mask). Fixture
  d10_excl_idiom (8 matched shapes, 3 near misses), difftest arms *-excl and two BROKEN self-tests.
- gamebuild for every port (prop/guest-lifter/gamebuild-mk; patch: no generated-C change): mk/gamebuild.mk gives
  defaults from the port's usual names (GAMEBUILD_ID = GAMELIB_ID, LIB = notdir GAMELIB, CFLAGS = GENFLAGS minus -I,
  INCLUDE = GENFLAGS -I folders, LINK = GAMELIB_SHARED, ENTRY = tools/gamelib_entry.c, GENERATOR = glgen a32 for
  arch = a32 else a64, PATCHES = the profile's .tsv [+ _local.tsv] or none, HINTS = c_bytes + weights from the
  generated C); a .py patch table is refused (no Python in builds). New `guestlifter-gamebuild-kit`: the profile with
  relative paths + gamebuild-src/ (headers, entry, HLE list, patch tables). tools/gamebuild: `patches` takes up to 4
  tables (one --patches each, make gen's order); the A32 lane (generator `glgen a32`) gets no --no-patches (gen32
  rejects it: the A32 build failed before this) and refuses a patch table (exit 3). Tests: test_gamebuild (3 cases).
- setup start CPU check (prop/guest-lifter/gamebuild-setup-cpu; core + sys-host): core/binders/nxglue_setup.h runs
  `{builder}/bin/gamebuild --check-cpu <lib>` before booting a READY library that has <lib>.cpu (CONTRACTS r14
  setup check); 10 / 11 move <lib>.id aside (<lib>.id.othercpu) and run the setup screens (rebuild). sys-host EXEC
  exit words for 7 (not enough memory) and 8 (CPU below the nxglue floor). Test: t_binder_setup cpu check case.
- glgen --census FILE (prop/guest-lifter/glgen-census; patch: no generated-C change): the relaxation census of
  research/lift-overhead-20261127.md 4.6, per function from the guest words (LR read as data, sp escapes, variable
  frames, msr/mrs fpcr, exclusive load/store counts) plus the imported unwinder/throw symbols; a TSV that is
  game-derived (local only, never committed). A relaxation key may be switched on for a port only with a clean row.
- Exactness oracles real (prop/guest-lifter/oracle-floor; patch: no generated-C change; S0 of
  research/lift-overhead-20261127.md): case floor in every suite (difftest.py FLOOR_FNS x --cases per arm, difftest32
  FLOOR_CASES, T0 T0_FLOOR_PCT of the vectors, test_simd --min-cases): an arm that compares too little, or a run that
  compares nothing, FAILS instead of passing. `--no-skip` / T0_NO_SKIP=1 fail on a skipped host or arm. New target
  `make test-oracles` (T0 + T1 + difftest32 in that gate form, no Python generator; RELAX="key=val ..."). difftest32's
  default generator is glgen's A32 lane (`$GLGEN a32`), test_simd lifts through glgen (`--lift-words0`, new: the
  per-word records NUL-ended with the C text unchanged) instead of the removed Python lifter. Masked relaxation arms:
  the relaxation mask table lives in glgen next to the profile keys (`glgen profile --relax-masks`); difftest
  `--relax KEY=VAL` adds X+KEY twins compared with X under only that mask, and an always-on self-test (a stand-in R1:
  LR constants dropped) must pass under the lr=host mask, be caught without the mask and be caught with a second
  planted bug outside it.
- glgen --nce-table (prop/guest-lifter/glgen-nce-table; patch: no generated-C change): the C++ generator writes
  <name>_nce.c, the NCE site table (code/data ranges, replace hooks), as gen.py did, instead of refusing the option.
  Without it every a64-native difftest arm (T1, `--oracle native --gen-a glgen`) errored and compared 0 cases.
- glgen --libsig-names TSV (prop/guest-lifter/glgen-libsig-names; patch: no generated-C change without the option): the
  port of the gen.py option (never merged there) that names open-source library functions from a local libsig TSV
  (addr relative to the module base, lib, version, name, method, confidence, evidence; high/med rows). Applied after
  module symbols, PLT imports and vtable slots, only to functions without a name (an anonymous vt<id>_ label may be
  replaced): C name <lib>_<name>, comment "<lib> <ver>: <name> (libsig <method>, <conf>)", guest_syms.tsv source
  libsig. Profile key `libsig` (a path, {module} = the module) now works with glgen; the TSV is game-derived and stays
  local. Only names and comments change.
- floor flags for builds with no probe (prop/guest-lifter/gamebuild-floor-flags, on cpumap-use; owner 11-27 "even
  cross compiling we don't have to pick generic"): cpuprobe.h CP_FLOOR_X86_CFLAGS `-march=x86-64-v3`,
  CP_FLOOR_A64_CFLAGS `-march=armv8.2-a+lse+crc+rdm+dotprod+fp16` (rcpc required of the machine, kept out of the
  flags: LDAR -> LDAPR); mk/guestlifter.mk reads them (GUESTLIFTER_FLOOR_CFLAGS_X86/_A64, GUESTLIFTER_GENARCH by
  ARCH) for ports' GENARCH; gamebuild turns AArch64 -march=armv8.N-a+f into zig's -mcpu=generic+vN_Na+f (fp16 ->
  fullfp16). Codegen change for ports that adopt GENARCH (not by itself). Tests: test_gamebuild 2, test_mk 2.
- On-device CPU probe on by default (prop/guest-lifter/cpumap-use, CONTRACTS r16; patch: no generated-C change):
  `gamebuild` without `--cpu` = `--cpu auto` (owner 11-27: "to their fullest", no A/B); the shipped `cpumap.tsv` has
  `use aarch64 features tune` and `use x86_64 level tune`, no maxlevel cap (v4 on AVX-512 machines). `lrcpc` is not
  mapped (+rcpc would turn the guest's RCsc LDAR into LDAPR). Buildbox and gate builds (make) stay generic.
  Support floor (owner 11-27, no fallback): tools/gamebuild/cpuprobe.h CP_FLOOR_* (ARMv8.2+lse+crc+rdm+rcpc+dotprod+fp16 /
  x86-64-v3), shared with the library launcher; a build for this machine below it exits 8 before anything starts.
- Cheap call path L2 (prop/guest-lifter/l2-callpath, CONTRACTS r15, GUESTLIFTER_ABI 2: major; generated C changes for
  every lazy-form port, GAMELIB_ID moves once): dead tails are not emitted (L2a, ~-2.5 % C lines on port A/port B main);
  the entry check reads the thread's copy of the gate word in Cpu (gate_flags at 344, no GOT load from the game code
  library) and is emitted only in functions that call, jump out or loop; back edges of calling functions are
  LOOP_EDGE. Profile key `fnprof` (default off; on = every function checked, complete fnprof counts). core/rt r6:
  NxrtCpuOps.preempt_changed. L2c (LR from a function-wide base) dropped: clang -O1 already rematerialises the
  return-address constant as base + add (measured, plan 2.2).
- hle_override without a count limit (prop/guest-lifter/override-hash; patch: no generated-C change): the fixed
  1024-entry table and the linear scan in dispatch_slow become a growing array (registration order, rt_override_get
  unchanged) plus an open-addressing hash, so a port may override thousands of guest functions (a load-time scan that
  routes every copy of one inlined routine) and a dispatch miss costs a probe, not a scan of every override. The first
  registration of an address still wins; a different function registered again for it is dropped with a log line.
  tests/test_override.sh (make test): 5000 overrides found, unregistered addresses not, duplicates, order.
- Native-reference oracle T0 + T1 (prop/guest-lifter/native-oracle, lifter codegen L0; patch: no generated-C change):
  the lifter's reference is an AArch64 CPU, never another lifter. `glgen lift-block` lifts loose 1-8 word blocks
  through the generator's own scan + emit (mem or lazy form, `--plant` for the self-test); tests/t0 (C, no Python)
  generates synthetic cases, runs them natively on boards (t0native, record.sh) and checks the lifted blocks against
  the committed vectors (tests/t0/vectors.txt) on x86 and aarch64 at -O1/-O0 (make test-t0, in test-native). T1:
  make test runs the difftest with `--oracle native --gen-a glgen` (every lifted arm vs a64-native). The per-
  instruction comparison with the Python lifter (tools/oracle insn) left make test.
- On-device CPU probe for the game code build (prop/guest-lifter/cpu-probe, CONTRACTS r14; patch: no generated-C change,
  the default build is unchanged): `gamebuild --cpu auto [--cpumap f]`, `--probe`, `--check-cpu <lib>` (0 / 10 stale /
  11 unsafe), `<lib>.cpu` (mode auto whenever the probe applied here), builder `cpumap.tsv` (feat/core/use lines,
  `maxlevel=vN` caps the x86 level; x86-64-v4 autodetected, XCR0 ZMM checked). The shipped map has no `use` lines yet.
- Typed FP/SIMD effects (prop/guest-lifter/glgen-simd-typed, glgen rewrite step 6; patch: no generated-C change):
  `SimdC` prints every general register, sp and NZCV through wrappers that record what the instruction reads and
  writes (`SimdFx`, carried as `Insn::fx`), and reglocal takes an FP/SIMD op's register and flag effects from it, so
  the last text scanners (`du_text`, `fuse`, `fdef_text`, `vref`, `has_ctl`, `text_effects`) are gone. Under `--vlocal`
  the V operands come from the word's asm form through one free function, `simd_asm` (the second asm-mode `Lifter`,
  `Module::asm_lifter` / `RlModule::asm_lifter`, is gone). `AsmInsn` holds its V registers as a mask and its general
  operands and constant in fixed fields (no `std::set`, no vectors); `Insn` holds it by value (no `shared_ptr`). The
  memory-form asm batch counts its scratch registers (`AsmScratch`) instead of printing the whole batch on every
  push to test the limit. Oracle: base vs tip glgen over the corpus (port L rows added) and the A32 arm, `--lift-words`
  base vs tip, plus a per-word check that the recorded effects equal step 5's text scanners on the printed C over
  every corpus module word and 2^24 random words.
- Register policy at emit (prop/guest-lifter/glgen-emit-policy, glgen rewrite step 5; patch: no generated-C change):
  every register name in an instruction's C comes from a `CWriter` (glgen/emit/cwriter.cpp) in one of two forms, the
  Cpu struct (`c->x[3]`, `c->sp`, `c->nzcv`, `COND_EQ(c)`, `adds64(c, `) or the locals of a register-local function
  (`x3`, `sp_`, `nzcv`, `LCOND_EQ(nzcv)`, `l_adds64(&nzcv, `). reglocal lifts each instruction in the local form, so
  its text rewriter (`conv`: `sub_rx`, `replace_all`, `sub_flagfn`, `sub_cond`) and the per-function copy of the
  rewritten text (`F::code`) are gone; emit/int.cpp and simd_c.cpp print through the writer (`SimdC` holds one per
  lift, `Lifter::lift` takes it and is const). rl_emit's svc and FPCR-write tests read the decoded instruction instead of
  searching the text, and its register lists name registers through the writer. Oracle: base vs tip glgen over the
  corpus and the A32 arm, plus a per-word check that the old rewriter applied to the memory form equals the local form
  over every corpus module word and 2^24 random words, `--simd c` and `asm`.
- Effects from the typed instruction (prop/guest-lifter/glgen-effects, glgen rewrite step 4; patch: no generated-C change):
  reglocal's per-instruction answers (registers read / written, NZCV read / written, the callee-saved spill, rt_svc,
  a conditional write) come from `ir::effects(inst)` (glgen/ir/effects.cpp, a table over `Op`) instead of scanning the
  instruction's C text. The table follows the text's rules where they differ from the architecture (header of
  effects.cpp; listed for the output epoch, step 12). FP/SIMD under `--simd c` keeps its text scan until step 6. The
  first commit of the series carried a `-DGLGEN_XCHECK` build that checked effects() against the old scanners on the
  whole corpus and on 2^24 random words (`--lift-words`); the second commit removes the cross-check and the spill
  scanner (`is_save`). A CASP whose Rs or Rt is register 31 still stops the generator, with the same message.
- a32 ports in an SDK bundle (prop/guest-lifter/a32-sdk-mk 11-22; patch: no generated-C change; every a32 port's GAMELIB_ID moves once): the mk named files a bundle does not ship. (1) GL_HLE for `hle = lib:include/<p>` is under GUESTLIFTER_INCDIR (the bundle keeps the headers in include/, the monorepo's INCDIR is GUESTLIFTER_DIR/include: unchanged there), so `guestlifter-gen` no longer stops on a missing hle32_symbols.txt in a bundle. (2) With glgen (the default) GUESTLIFTER_GAMELIB_SRCS of an a32 port is glgen's sources + the a32 CPU headers + the profile, like a64 (it listed gen32.py / lift32.py ..., absent in a bundle, so `cat` failed and the id hashed nothing); GUESTLIFTER_GENERATOR=py keeps the Python list. tests/test_mk.sh: 4 cases.
- r13 transition (prop/guest-lifter/rt-impl-unit 11-22; patch: no generated-C change, no ABI change): src/guestlifter_rt.c, the library's implementing file of the header-only runtime, and GUESTLIFTER_RT_SRCS naming it (deprecated) for ports not switched to their own implementing file; their pre-r13 rule links again (the r13 landing left 11 port mains with an undefined runtime). G0 lifter-rt-impl accepts that one file, fails a switched port that still lists GUESTLIFTER_RT_SRCS, counts the rest. guestlifter-gen fails on a missing profile hle file (was dropped silently). tests/test_mk.sh covers both.
- glgen moves to modules/guest-lifter/glgen (prop/guest-lifter/glgen-home, owner glgen-home 11-22; patch: no generated-C change; the source texts of modalias.cpp and patches.cpp change by one include line, so every GAMELIB_ID moves once). git mv of tools/guest-lifter/cpp; the generator ships to users, so it leaves tools/. The mk finds it as GUESTLIFTER_GLGEN_DIR (the lifter dir's glgen/ in an SDK bundle, else ../../modules/guest-lifter/glgen); a port's GUESTLIFTER_DIR is unchanged. sha256.h stays in tools/gamebuild (builds add -I). Also: Makefile GLGEN_DIR, glgen-local.sh 4th arg, gamebuild/glgen/build.sh, tools/glgen-shipped.sh (shipped.sh no longer lists cpp/), vendor.sh and mksdk.sh copy glgen to glgen/, MANIFEST rows use ../../modules/guest-lifter/glgen/, layers.tsv row glgen, module_alone adds modules/guest-lifter.
- GAMELIB_ID names the C++ generator (owner 11-21, review F4; patch: no generated-C change, but EVERY port's id changes once, so each install regenerates once). With GUESTLIFTER_GENERATOR=glgen (default, a64) GUESTLIFTER_GAMELIB_SRCS is glgen's sources (cpp/*.cpp, cpp/*.hpp, tools/gamebuild/sha256.h, tools/glgen-local.sh), the CPU headers, the profile and the .tsv patch table (+ _local.tsv); the Python generator files are out of the hash (they stay in it only for GENERATOR=py and a32). Contents only, never the checkout path. tests/test_mk.sh: a glgen source byte moves the id; a copy at another path or a Python change does not. A cpp-only fix now moves the id (it did not before).
- glgen is its own oracle (prop/guest-lifter/glgen-idiom step 1, owner glgen-q1 11-21; patch: no generated-C change):
  cpp/PARITY and `make gen-cpp-parity` are gone (gen.py is retired, no C++ file mirrors a Python one any more);
  `tools/glgen-corpus.sh BASE TIP WORK [MANIFEST...]` runs two glgen binaries over the fixtures in every form and a
  local module manifest, compares the sha256 of every output file, and checks `--jobs 8` = `--jobs 1`
  (`make glgen-corpus`); `build/glgen-asan` (ASan + UBSan) runs through the same harness. CONTRACTS r12 wording:
  profile.py / modalias.py are no longer named as oracles.
- Generator tests without Python (prop/guest-lifter/glgen-idiom step 2; patch: no generated-C change): `make test-native`
  (in `make test`) runs tests/test_glgen.sh on glgen (goldens in 4 configs + clang syntax check, preempt loop_edge,
  patch goto labels from a data patch, --hle twice / --hle-keep / --prune) and build/glgen-unit (tests/glgen_unit.cpp:
  jtemu FMOV / FMADD window / reserved type, the 16-bit by-element Rm lifts). The fixture NSOs are committed
  (tests/fixtures/nso/*.nsofx, our own assembly, built once by tests/mknso.py) with a patch table and a cold keep list per
  fixture for tools/glgen-corpus.sh. `make golden` / `make bless` use glgen (bless writes the goldens from glgen now).
  Removed: tests/test_jtemu.py, test_lift_elem.py, test_patch_goto.py, test_preempt.py, test_hlekeep.py (test_golden.py
  stays: test_golden32.py and test_hottext.py import it). Still Python until their step: test_names (step 11 --names),
  test_hottext (step 11), test_ehframe, test_sym / test_crash_report (developer tools), the A32 tests (A32 lane), difftest.
- `glgen --decisions FILE` (step 2): the analysis decisions as data, schema guest-lifter-decisions/1 (functions,
  emitted, abi_entries, tables, jt_suspect, hle, nonabi, local, vlocal, ipa, cold; hot = null until --hot-list), the
  dump tools/oracle_decisions.py compares. glgen records vlocal at any --jobs (gen.py only at --jobs 1).
- Typed instructions, integer groups (prop/guest-lifter/glgen-idiom step 3; patch: no generated-C change): cpp/ir/inst.hpp
  (one 24-byte `Inst` per guest instruction: `Op`, `Cond`, `Reg`, operands, the target as a value, `Why` for a trap;
  `RegSet` / `Effects` types for step 4), cpp/a64/decode.cpp (word, pc -> Inst, `noexcept`, total: an encoding the
  lifter does not handle is `Op::Trap` with a reason, not an exception) and cpp/emit/int.cpp (Inst -> the same C text,
  register memory form). `Lifter::lift` is decode + emit for the integer groups; FP/SIMD and CRC32 still print from the
  word. `Unsupported` is thrown at one place only (`Lifter::lift`, for the callers' trap text until step 8).
  The build globs take cpp/*/ (Makefile GLGEN_SRCS, mk GL_GLGEN_DEPS, tools/glgen-local.sh, glgen/build.sh, shipped.sh),
  and so does the GAMELIB_ID source list (mk GL_GLGEN_SRCS: cpp/*/*.cpp cpp/*/*.hpp, so the layer folders cannot escape
  the hash; tests/test_mk.sh: a subfolder byte and a new subfolder file move the id). Every port's GAMELIB_ID changes
  once more (the C is byte-identical: a regen + relink, no recompile).
  NOTICE / MANIFEST: lifter.cpp, a64/decode.cpp, emit/int.cpp are derived from LASRecomp runtime/gen/lifter.cpp@3dcde482.
- glgen a32 (prop/guest-lifter/gen-cpp-a32 P4 + wiring, 11-21; patch: no generated-C change): glgen/a32 (modules/guest-lifter/glgen/a32), the C++ port of
  guestlifter/a32/gen32.py (byte-identical: fixtures, 600k words, 6 real modules / 526 files), is in the one glgen
  binary as `glgen a32 <gen32.py args>`; arch = a32 ports generate with it by default (GUESTLIFTER_GENERATOR=py keeps
  gen32.py as the oracle). vfp32 links the vendored capstone 5.0.9 ARM disassembler (modules/guest-lifter/glgen/third_party/capstone, BSD-3-Clause,
  C, built by tools/glgen-local.sh, make glgen-cpp and glgen/build.sh; about 6 s more for the local glgen build).
  `make glgen32-cpp` is now an alias of glgen-cpp; tools/gen-cpp-cmp32.sh runs `glgen-cpp a32`.
- No Python in a build (prop/guest-lifter/gen-cpp P3, owner 11-21; patch: no generated-C change): the mk reads
  guestlifter.profile with `glgen profile <profile> check|get K|modules|base M|hle-modules|aliases` (cpp/profile.cpp)
  and checks module_alias with `glgen modalias <alias> <target>` (cpp/modalias.cpp), in place of profile.py and
  modalias.py (kept as the developer oracles: tests/test_profile_cpp.sh and tests/test_modalias.py compare status, output
  and messages). `GUESTLIFTER_TOOL` = `GUESTLIFTER_GLGEN` when it answers `glgen profile --rev`, else
  build/guestlifter/glgen, built at parse time when missing (tools/glgen-local.sh: one compiler per file, about 6 s;
  also the rule for make gen; shipped). tests/test_mk.sh: python on PATH is never run by show + guestlifter-gen.
- The C++ generator is the generator (prop/guest-lifter/gen-cpp P3, owner 11-21: no Python in a user's distribution; patch:
  no generated-C change, byte-identical to gen.py). `make gen` (mk/guestlifter.mk guestlifter-gen) runs glgen:
  `GUESTLIFTER_GENERATOR=glgen` (default) | `py` (gen.py, the developer oracle; still what EXEC=native, libsig and
  llm_names need); `GUESTLIFTER_GLGEN` = `$(NXGLUE_SDK_HOST)/tools/glgen/glgen` with an SDK bundle, else
  `build/guestlifter/glgen` built from the shipped cpp/ (`GUESTLIFTER_CXX`, default g++). Profile `patches` takes
  `none` or a `.tsv` (default `tools/game_patches.tsv`); a `.py` table is refused at gen time under glgen. glgen takes
  the glgen command form (`a64` first, `--version`; `a32` refused until the A32 lane). The demangler is in-process
  (libstdc++ __cxa_demangle with GNU c++filt's word rules): hosts without c++filt (Batocera) now write the same names.
  `make glgen` / the builder's glgen/ are the native C++ binary (tools/gamebuild/glgen/build.sh, glibc 2.35 floor);
  tools/gamebuild/freeze (PyInstaller) is gone. shipped.sh ships cpp/ and tools/gamebuild/glgen/.
  GUESTLIFTER_GAMELIB_SRCS is unchanged (gen.py's hash still names the generated C: the two are byte-identical and
  cpp/PARITY ties them), so no port's GAMELIB_ID moves with this change.
- Profile `hle = lib:<path>`: the mk reads <path> under GUESTLIFTER_DIR (a port that builds from the monorepo checkout names
  src/a32/hle32_symbols.txt without a vendored copy). Other values are unchanged. Generated C: none (patch).
- `make builder BUILDER_ARCH=x86_64|aarch64` (tools/gamebuild/builder.sh): the on-device builder folder a release ships (setup design 3.4; boards extract it into ports/.nxbuilder/): zig 0.17.0 for the arch (pinned sha256, slimmed to C for Linux), glgen frozen from this tree (refuses a freeze of another or a dirty tree), bin/gamebuild cross-built with zig cc -target <arch>-linux-gnu.2.17, licenses/, and a VERSION file (nxbuilder = 1, arch, zig, gamebuild, glgen, guest-lifter). Generated C: none (patch: packaging only).
- mk: a port may build from the library checkout itself (GUESTLIFTER_DIR = the monorepo tools/guest-lifter, no vendored copy): guestlifter-check then names the checkout instead of failing on a missing pin; GUESTLIFTER_REV gives the commit for a build-info line (the pin commit for a vendored copy). Generated C: none.
- Patches as data (prop/guest-lifter/gen-cpp P2b; patch: no generated-C change): `gen.py --patches FILE` (repeatable)
  reads a port's instruction patches as a tab-separated table (game_patches.tsv: build, addr, expected word, C text with
  `${fname 0x..}`, `${cond}`, `${target}`, `$$`; guestlifter/patchdata.py), in place of the game_patches module's
  PATCHES_BY_BUILD; glgen passes a non-.py patch file through as that option. The C++ generator (build/glgen-cpp) reads
  the same file (cpp/patches.cpp) and now also takes --cold-keep. Profiles and make gen still use game_patches.py (P3).
- CONTRACTS r13 (owner O1 11-21; was r12 on its branch): the runtime is header-only, include/guestlifter/guestlifter_rt.h (stb style: one port file defines GUESTLIFTER_RT_IMPLEMENTATION). src/dispatch.c, fnprof.c, nce/nce.c, a32/*.c moved byte for byte into include/guestlifter/rt/*_impl.h; GUESTLIFTER_RT_SRCS removed; src/nce/nce_a64.S stays (GUESTLIFTER_NCE_SRCS; an SDK bundle ships it as lib/libguestlifter_nce.a). Generated C: none (patch). Ports: one implementing file at their switch.
- sym.py needs a guestlifter.profile (--profile, $GUESTLIFTER_PROFILE, or the port root / tools/); the built-in module table of the first port is gone (it stops with an error naming the fix). Test profiles renamed tests/profiles/ref-a64.profile / ref-a32.profile (prefixes REFA64 / REFA32; values unchanged otherwise). Generated C: none (patch).
- nso.py reads the dynsym count from DT_GNU_HASH when a module has no DT_HASH, and decodes DT_RELR packed relative relocations into relocs (SDK 20 modules; found on one game). Generated C: none for modules that have DT_HASH and no RELR (port A, port L); modules without DT_HASH gain sdk symbols.
- Golden tests: `--informational` (test_golden.py, test_golden32.py), `make golden` (strict) / `make golden-info`; tools/gate ORACLE runs golden-info after a passing oracle and reports golden diffs as INFO (behaviour checks, not byte-identity, gate generator changes; re-bless with make bless once the oracle passes). `make test` stays strict as a change detector. Generated C: none.
- difftest32 needs no setarch (patch: test harness only): the lifted harness (harness32.c) is a static
  PIE, so it, its heap and its stack sit above 4 GB with or without ASLR, and it reserves the 32-bit guest space
  PROT_NONE itself (MAP_FIXED_NOREPLACE; fallback: the image and window alone, with a printed note), so a wild guest
  pointer faults the same way in every run. difftest32's runner never uses `setarch -R` (difftest.py's a64 arms still do).
- Oracle module trace rule (tools/oracle_trace.py): B passes against the A~A2 noise run with a margin (diverging threads <= noise + max(2, noise), equal events >= 0.75 x noise, thread delta <= noise + 1); A vs A can no longer fail on run-to-run timing (tests/test_oracle_trace.py).
- A32 NEON f32 flush-to-zero (prop/guest-lifter/a32-neon-ftz; minor: generated C changes for every arch = a32 port in
  NEON .f32 arithmetic / pairwise / compare lowerings): AArch32 Advanced SIMD always runs with the standard FPSCR
  (FZ = 1), so denormal operands are signed zeros (cpu32.h neon_z on vadd/vsub/vmul/vabd/vmla/vmls/vfma/vfms/vrecps/
  vrsqrts and the float compares), tininess is judged before rounding (neon_mulf / neon_fmaf: a result of exactly
  +-2^-126 is rechecked exactly), vpadd/vpmax/vpmin .f32 results are flushed (they were not), and VRECPS / VRSQRTS are
  the AArch32 non-fused steps (product rounded first; vrsqrts was 1 ulp off). difftest32: the dt_neon waiver is gone,
  new dt_neonf fixture function, f32 edge values (denormals, zeros, smallest normals, inf, qNaN) in the seeded state.
  Scalar VFP is unchanged (plain host float; FPSCR.FZ is not modelled).
- Behaviour oracle remainder (prop/guest-lifter/oracle-remainder): `tools/lift_one.py`, the lift-one
  protocol (one instruction in, its C out, JSON lines) and `tests/oracle/idiff.py` + idiff_harness.c, per-instruction
  lifter A vs lifter B on seeded states, a64 and a32, x86 and aarch64 hosts (`oracle insn`, `make idiff LIFT_B=`);
  `tests/difftest/difftest32.py` + harness32.c + harness32n.c (freestanding armv7) + fixture a32/a02_difftest.s: A32
  per-function difftest against the AArch32 CPU (qemu-arm or a board, DT_RUNNER_ARM) with gen-B twins (`oracle
  difftest32`, `make difftest32`, in `make test`); tests/oracle/a32enc.py (the A32 classes, shared with test_lift32.py);
  mknso32.build returns the symbols; tools/gate tier ORACLE (monorepo). Finding: A32 NEON float ops do not flush
  denormal inputs (AArch32 standard FPSCR), waived in difftest32 with its reason. Regen class: none (tests and tools only).
- gamebuild runs sdkbind (prop/guest-lifter/gamebuild-sdkbind, CONTRACTS r11, ABI 1 no change): profile keys sdk_bind, sdk_bind_deny, sdk_keep, sdkbind, sdkbind_profile, sdk_include; the bind plan feeds the generator (--hle lists) and thunks.c is a keyed unit. No change without sdk_bind. Regen class: none.
- module_alias (prop/port-l/module-alias, CONTRACTS r10, GUESTLIFTER_ABI 1 no change): profile key `module_alias = <alias>=<target>`
  (default off): a module that is a byte copy of an earlier one except rodata (guestlifter/modalias.py checks it at gen
  time) is not lifted; the runtime maps it as data only, never runs its init/fini or code (`gl_module_alias`,
  include/guestlifter/modalias.h; an entry into it is a named FATAL). Regen class: none without the key; with it the
  alias's generated folder is emptied (port L: -136.6 MB of C). Patch-level for every port that does not set the key.
- analyse each function once (prop/guest-lifter/analyse-once): gen.py built reglocal.F twice per function (the nonabi
  pass and emit()); the nonabi pass now keeps its F for functions emitted in the locals form and emit() reuses it
  (use/def sets interned). Generated C: none (byte-identical). Prototype figures (port A main+sdk, x86 args): generator wall
  -27 %, peak RSS +45 %; Dragon Q6A sdk -11 %. Regen class: none.

## Unreleased (CONTRACTS r8 + r9 PROPOSED, GUESTLIFTER_ABI 1 (no change))
- SDK binding (prop/main/sdk-hle-mechanism, design sdk-hle-design-20261119): profile keys sdk_bind, sdk_bind_deny,
  sdk_prune, prune_keep (default off: no change); gen.py `--hle` repeatable, `--hle-keep` (hle_<symbol>__lifted twins
  for dual builds), `--prune` / `--prune-keep` reserved (S3); mk GUESTLIFTER_SDKBIND; hook rt_cold_miss.
  Regen class: none for every port (no new argument without sdk_bind; tests/test_hlekeep.py).
- Behaviour oracle (prop/guest-lifter/behaviour-oracle): `tools/oracle` judges generator A vs
  generator B by behaviour (docs/oracle.md): difftest generator field (`--gen-a/--gen-b/--ab-only`: every lifted pass
  arm gets a `~B` twin, and `~B@<ref>` against its reference, the real CPU on aarch64); `gen.py/gen32.py --decisions
  FILE` (guestlifter/decisions.py: functions, tables, non-ABI, register-local, cold/hot sets as JSON) and
  tools/oracle_decisions.py (compares as data, not text); whole-module runs of a port through its own `make gen` (a
  GUESTLIFTER_PY shim) with decisions, SVC traces (core/rt trace_replay B for core/rt ports) and frames compared, a
  second A run as the noise floor; tests/oracle/broken_gen.py, a deliberately broken generator for `oracle selftest`;
  tests/test_oracle.sh in `make test`. Regen class: none (`--decisions` is off by default; the output is unchanged).

- gamebuild content keys + kept object cache (CONTRACTS r8; decisions 11-18 #119; prop/guest-lifter/gamebuild-tool):
  objects keyed by compiler identity + flags + environment + target + the unit's C + the headers it read (-MD), not by
  GAMELIB_ID; a kept cache in the port's data root (`<out folder>/.nxbuilder/cache/<target>`, `--cache`, LRU prune), link
  reuse when the objects are the same. A lifter update recompiles only the units whose C changed. Generated units no
  longer get -DGAMELIB_ID (only the entry). Regen class: none (no generator or header change).
- glgen, the shared frozen generator: tools/gamebuild/freeze (glgen.py entry for gen.py and gen32.py,
  `--patches <file>`, PyInstaller spec, freeze.sh per arch, check-bundle.sh licence release check). Replaces the
  per-port generator bundles. Regen class: none (the generator's output is byte-identical to the source
  checkout's).

## 0.2.3 (2026-11-18, local) - CONTRACTS r7, GUESTLIFTER_ABI 1 (no change)
Version jump 0.1.2 -> 0.2.3: guest-lifter now carries the same version as gfx-host, sys-host and input-host
(no 0.1.3). Everything since the 0.1.2 tag (1ba65dd):
- tools/gamebuild (CONTRACTS r7; prop/main/gamebuild): the game code builder as a standalone
  child process (setup flow S3): build profile (mk/gamebuild.mk `guestlifter-gamebuild-profile`), progress protocol
  `nxp 1` on --progress-fd, keyed object reuse + --resume, atomic library + .id, process-group children with
  PR_SET_PDEATHSIG, RAM / disk / temperature guards and the build-speed job choice. Started from port A
  runtime/gamebuild.c (8af9176). Regen class: none (no generator, header or generated-code change). Test
  tests/test_gamebuild.sh.
- non-ABI callee-saved writes (prop/port-l/callee-clobber): a function in abi_starts that writes an x19-x28 or v8-v15 register it
  never stores to the stack (a machine-outliner body such as `mov x23, x0; b memcpy`) is non-ABI: baseline form, and its
  direct callers sync fully. With regs lazy the callers had kept the old x23 (port L: NULL + 0x10 store after the new-game
  autosave notice). Stat `nonabi_callee_write`. Caller side: a direct call after which the caller reads x8-x17 or the
  flags before writing them (`adrp x8, g; ldr x8, [x8, #off]; ret`, `cmp x0, x1; ret`) makes the callee non-ABI too (lazy
  callees store only x0-x7 at a return; callers never reload the flags); stat `nonabi_result_temp`. Regen class: emit (lazy/strict profiles; the outlined bodies and their
  callers), none for regs mem. Test d08_outlined (lazy arms differ without the rule).
- window defaults (CONTRACTS r6; prop/main/window-defaults): new `--adr-window` / profile `adr_window`
  (default 48; was a fixed 12), `jt_window` default 48 -> 64, and a far-guard sanity rule (a guard more than 16
  instructions back that gives a one-target table, or whose compare register is not read before the br, labels the br
  `all`). Regen class: emit (more tables resolve, fewer split functions) in modules with ADR tables or guards 17+ back;
  tables-only elsewhere. Pins `adr_window = 12`, `jt_window = 16` reproduce the old scan. Tests f11_adr_window, f12_jt_far_suspect.
- a32 runtime layer (CONTRACTS r5; prop/port-e/a32-runtime): port E's runtime/a32
  dispatch32, hle32.h, sjlj32, divide32 and hle32_symbols.txt, its kernel.c rt32_svc (now src/a32/svc32.c) and its
  fnprof.c A32 watches (src/a32/fnprof32.c) are `src/a32/`; src/dispatch.c gains the Cpu32 crash dump and src/fnprof.c
  the watch call, both under `#ifdef GUESTLIFTER_A32`. mk: `GUESTLIFTER_RT_SRCS` for a32, new `GUESTLIFTER_RT_CFLAGS`
  (empty for a64) and `GUESTLIFTER_A32_HLE`. Changed on the way: the HLE_SKIP and A32 watch knobs go through ct_env (the
  port prefix, was SCARED_ by name), the NVN stack log is the port's (optional `rt32_hle_trace_hook`), rt32_svc FATALs off
  a guest thread (was a NULL dereference). Regen class: none (no generator or generated-code header change); a64
  dispatch.c / fnprof.c preprocess and compile (-O2, x86_64 + aarch64) to the same bytes. Test tests/a32rt.
- analyze.py EH discovery never raises: every DW_EH_PE value format (absptr, uleb/sleb128, udata/sdata 2/4/8) and
  application (pcrel, textrel, datarel, funcrel, aligned, indirect); a MOD0 pointer at `.eh_frame` itself (no
  `.eh_frame_hdr`, header version != 1) or an unreadable header table walks the `.eh_frame` CIE/FDE records; an
  undecodable record is skipped with one warning per module. Idea and decoder after nxrt f82b856 (Unlicense).
  Regen class: identical for every profile (all 59 A64 modules on the buildhost give the same start list, VERIFIED
  by a local comparison). Test tests/test_ehframe.py (synthetic ELF + hand-built records).
- tools/crash_report.py (new, tooling only): reads the dispatch.c crash header of a run log and names the faulting
  lifted function (module + offset, generated C definition, C line with a line-info .so), the guest loads/stores
  matching the fault address, the last host call, register hints, and the guest call chain by lifted function; the
  loader's `loaded ... at` bases win over the profile. docs/SYMPTOMS.md: bring-up crashes -> cause -> where to look.
  Modelled on nxrt (fedebuonco/nxrt, Unlicense) tools/crash_report.py + docs/SYMPTOMS.md. Test
  tests/test_crash_report.py (fixture c01_crash.s). No generated-C change.

## 0.1.2 (2026-11-17, local) - CONTRACTS r4 (a32 frontend, profile key arch; coldmode key), GUESTLIFTER_ABI 1 (no change)
Regen class vs 0.1.1: aarch64 `--regs lazy|strict` only for games with CRC32 instructions with Rd == Rn/Rm (port I: emit); every other profile identical (port A x86 + a64: byte-identical, VERIFIED by a local regen diff). New in this release: a32 frontend, patch goto labels, coldmode, NCE (opt-in), --ipa-masks and --hot-list (off), crash header names the last host call, regen-diff metadata class.
- Test harness: native difftest runs go through `setarch -R` (ASLR off) when setarch exists. One G0 run of batch C showed `x86-lazy-vl-ret2-ipa d05_nce f_7000000158 case 39: outcome ok want segv` once; 56 reruns (20 idle, 36 loaded) did not repeat it. Likely cause (UNVERIFIED): a seeded pointer-like value landing in an ASLR-placed mapping in one process and not the other. No library code change.
- Fix (generator, every target): a hand-written patch (game_patches.py) that jumps inside its own function
  (`goto L_<addr>;`, e.g. straight to a catch block only a landing pad reaches) now gets that target as a label;
  before, the generated C did not compile. A target outside the function is an error. Each patch is still called
  once. Regen class: none for a port whose patches hold no goto (port A, port I: identical); port G (from its gen.py,
  ca4a86f) needs it. Test tests/test_patch_goto.py (f02_calls, x86-mem / x86-lazy-vl / a64-lazy).
- a32 frontend (CONTRACTS r4; prop/port-e/a32-frontend): `guestlifter/a32/` (gen32, lift32,
  vfp32, nso32, guestsyms32) and `include/guestlifter/a32/` (cpu32.h, cpu32_state.h, guest32.h, crypto32.h), moved
  from port E rb 7e6ff0a byte for byte except gen32.py's coldmark import (the shared `guestlifter/coldmark.py`, same
  file). Profile key `arch = a64 | a32` (default a64); mk runs gen32.py for a32. Limits: regs mem only, no Thumb
  (CONTRACTS r4). Regen class: none for every a64 profile (gen.py and its headers untouched; goldens unchanged); port E
  through guest-lifter = identical to its own gen. Tests: golden32 (a01_core, 2 configs) and the Unicorn oracle
  test_lift32 (local, SKIP without Unicorn).
- Test only: tests/test_lift_elem.py (from port D ddebc64, run by `make test`): by-element FP/SIMD with 16-bit lanes
  names Rm as v0-v15 (M is part of the lane index), the lifter.py fix the ports carried; a copy without the fix fails
  2 of 5 checks. No generated-C change.
- Option (proposal b3, from port F 05c8431), default unchanged: profile key / mk value `coldmode = optnone | licm`
  and tools/coldcc.sh (shipped). With licm, a generated file holding cold-giant marks compiles at GENOPT with
  `-mllvm -disable-licm-promotion`, capped at 6 GB virtual / 600 s, falling back to the optnone build of that file, one
  log line per file (`GUESTLIFTER_GEN_CC`). Generated C unchanged in both modes (no regen class); GAMELIB_ID input only.
- Debug: the fatal crash header (`rt_fatal_trace`) prints the guest pc and, when pc is an HLE slot, ` (last host call:
  <name>)` (from port E 935f9fa, the A32 form). pc is the last indirect target, so a direct `--hle` body call is not
  named. Fatal path only; no generated-C change, no ABI change.
- Fix (aarch64 hosts, `--regs lazy|strict`, inline-asm form): a CRC32 instruction whose Rd is also Rn or Rm (the usual
  compiler form, `crc32b w9, w9, w8`) lost its input: the pinned temporary was write-only, so the running CRC was
  whatever the host register held. reglocal.py asm_batch now records an instruction's defs after all of its uses.
  Regen class: emit, aarch64 lazy only, only in games with CRC32 instructions (port I: the resource-size-table hash);
  x86 (C form) and `--regs mem` unchanged. Fixture d03_loops.s crc_bytes (difftest caught it: 19 cases).
- CONTRACTS r3 (2026-11-16): NCE native execution (src/nce, hooks, profile keys exec / nce_lift / nce_svc_simd, mk EXEC, gen --nce-table); opt-in per port, ABI 1 unchanged, flag-off output unchanged.
- Experiment (perf roadmap M8, lever L2 step R0), off by default: `gen.py --ipa-masks` (`--regs lazy|strict`). Per
  locals-form function, a may-read, may-write and must-write (x0..x(ret_regs-1)) mask over the direct-call graph
  (least fixpoints; unknown calls, svc, dispatch and non-locals callees count as every register; no call-standard
  assumption). A direct bl to a masked callee stores only the dirty argument registers the callee may read or may write
  without always writing, and reloads only what it may write (+ x30); a return also stores argument registers a masked
  call left dirty. Writes `<outdir>/ipa_masks.tsv`. Flag off: generated C unchanged (goldens 30/30 as before, port A
  main x86 + aarch64 regen identical). New golden config `x86-lazy-vl-ipa` (10 runs), fixture `d05_masks.s`,
  difftest arms `x86-lazy-vl-ipa`, `x86-lazy-ipa`, `x86-strict-ipa`, `x86-lazy-vl-ret2-ipa`, `a64-lazy-ipa` and
  three BROKEN mask arms. No CONTRACTS change (not a profile key yet). A port that turns it on must put the flag in its
  GAMELIB_ID inputs (port A hashes GENFLAGS, not the generated C).
- Experiment (perf roadmap L1, hot-text ordering), off by default: `gen.py --hot-list FILE` (guestlifter/hottext.py).
  The list is address-only (guest entry address + samples). Each chunk gets section prototypes after its
  #include lines: listed functions `.text.hot.<fn>` (one section each), the rest `.text.unlikely.gl`; function bodies
  unchanged. Writes `<outdir>/hot_order.txt` (rank + symbol, a build product: never commit it with guest_syms on) and
  `<outdir>/hot.txt` (list hash + counts, for GAMELIB_ID). Link: lld `-z keep-text-section-prefix
  --symbol-ordering-file=<sort -n -m */hot_order.txt | cut -f2>`. `hottext.py build` makes a list from tsample runs;
  `hottext.py proof A B` checks generated C equal apart from the section prototypes. Test `tests/test_hottext.py` (in
  `make test`): proof, order file, per-function object code identical at -O1, lld layout. Flag off: generated C
  unchanged (goldens 30/30). No CONTRACTS change.
- Tests: fn-difftest (`tests/difftest/`, perf roadmap H3/M5), in `make test` and `make difftest`. Lifted functions of
  every fixture run on seeded guest states in each arm (`--regs lazy`, `lazy --vlocal`, `strict`, `lazy --vlocal
  --ret-regs 2`, aarch64 `lazy` under qemu-aarch64, aarch64 `mem` against x86 `mem`) and must match the `--regs mem`
  reference outside the arm's declared dead set; four deliberately broken arms must be caught. New fixtures
  `tests/fixtures/d0[1-4]_*.s` (calls, flags, loops, FP under AAPCS64; not in the goldens). No generated-C change,
  no CONTRACTS change.
- Optional weak hook `rt_thread_name_hook(const char *name)` (hooks.h): dispatch.c names the debug watch thread through it ("watch"); a port that does not define it is unchanged. No generated-C change, ABI unchanged (proposal prop/port-c/thread-name, port C keeps its cv-watch name).
- NCE step 2a (M17, branch prop/port-a/nce): `src/nce/` (nce.h, nce.c, nce_a64.S; aarch64 Linux hosts only) - the
  load-time scanner/patcher (SVC, MRS TPIDRRO/TPIDR, MSR TPIDR, CNTPCT/CNTVCT, CNTFRQ; DC ZVA + DCZID only when the
  host ZVA block is not 64 bytes), per-module islands with one trampoline per site, the BRK trap form, the shared
  guest-to-host stub, `nce_enter` and the return thunk. Design after Ryujinx NCE (MIT) as carried in Kenji-NX
  libryujinx_bionic 280c427 (MIT); our own code. fn-difftest arms `a64-native` and `a64-native-trap` (match
  `a64-mem`), `a64-mem@native` / `a64-lazy@native` (the native arm as the oracle of the lifted aarch64 forms), four
  BROKEN native twins (TPIDR slot, x18, v16, SP restore; all caught); fixture `d05_nce.s`. CONTRACTS r3 (11-16, with step 2); no generated-C change; harness seeds x16 = entry address and a TPIDRRO apart from
  TPIDR for every arm.
- NCE step 2b (M17, branch prop/port-a/nce): gen.py `--nce-table` (off by default; lifted output byte-identical
  either way, regen-diff on port A main + sdk, x86 and aarch64) writes `<module>_nce.c`: code ranges (reached by
  control flow from entries and labels), data ranges (the header, unreached undecodable words), replace hooks
  (`--hle` functions) and a census on stderr (site-like words in data / unknown). `src/nce`: islands in caller
  memory (`island_at`/`island_room`; a port's guest window is one mapping), the native counter form (`mrs cntvct`
  when the host counts at 19.2 MHz, `nce_set_counter`), the HLE stub and `nce_hle_island` (entries at the port's fake
  HLE addresses, kind NCE_K_HLE), replace hooks (`nce_hook_replace`, NCE_K_HOOK), the SVC stub reentrant (v8-v31 and
  its return on the host stack: a host call may run guest code again), the state word changed only by exclusive
  read-modify-write (kick bit kept), the seccomp net (`nce_seccomp_install`, `nce_seccomp_probe`, `nce_late_svc`)
  and the kick (`nce_kick_install`, `nce_kick`, `nce_kick_service`; signal SIGRTMIN+1 in the port). dispatch.c: one
  `rt_hle_call` for the lifted path and NCE; with `-DGUESTLIFTER_NCE` (mk `EXEC=native`, aarch64 Linux only) the
  native `guest_call`, `rt_hook_register` / `rt_hook_call`, the override list. mk: `EXEC=lifted|native` (gen folder
  `-nce`, `--nce-table`, `GUESTLIFTER_NCE_SRCS`); tools/shipped.sh ships src/nce. fn-difftest: the native arms use
  the generated site table; new arms a64-mem-hle, a64-native-hle, -counter, -latesvc (skipped where the net is not
  live: qemu-user), -kick; two BROKEN twins (HLE return slot, hook site); fixtures d06_counter, d07_hle (with a
  dynamic symbol: nso.inc NSO_EH_BEGIN_SYM), d08_spin. CONTRACTS r3 drafted, not in force.
- NCE step 2c (M17, branch prop/port-a/nce): crossing counters behind a debug switch (`nce_xc_on`, off by default;
  one load and branch per crossing when off): `nce_xc_kind[NCE_K_*]` counts host calls from native guest code by
  kind (nce_host_call), `nce_xc_hle[slot]` counts HLE slot calls from lifted and native code (dispatch.c
  `rt_hle_call` and its slow path, under `-DGUESTLIFTER_NCE` only: builds without EXEC=native are unchanged).
  fn-difftest arm `a64-native-xc` (counters on, must match `a64-mem-hle`, xc_hle > 0). No generated-C change.
  Fix: an SVC run from the SIGTRAP (trap form) or SIGSYS (late SVC) handler now runs with the NCE signals
  unblocked; before, threads it created inherited the blocked SIGTRAP and the first trap site there killed the
  process silently (Dragon Q6A, port A trap form with every thread native).
- Held for an `guestlifter/names.py` -> `gl_names.py` (LH2 item 3; branch prop/lh3/gl-names a40c4dc,
  byte-neutral, G0 green). CONTRACTS section 1 names the module and the ports' PyInstaller specs list it, so it waits
  for the owner (CONTRACTS: a section 1-3 change bumps the revision). LH2 item 7 (MSYS2 python3) waits for Windows.

## 0.1.1 (2026-11-14, local) - CONTRACTS r1, GUESTLIFTER_ABI 1 (no change)
Patch release: no generated-C change for any profile (goldens untouched). Library work before LH3 (port C + port D).
- check.sh ignores `__pycache__/` and `*.pyc` in the vendored copy; mk exports PYTHONDONTWRITEBYTECODE=1 (LH2 item 1).
- `make contract-check` adds `-Iinclude/guestlifter` after the port's runtime (LH2 item 2).
- mk: `PREEMPT` on the command line overrides the profile's preempt (LH2 item 4); `GUESTLIFTER_PREEMPT` exported;
  guestlifter-info prints the values and the pinned args.
- mk: `GUESTLIFTER_PIN_GENARGS` = the profile's pinned gen.py arguments for an install-time build, same order as
  port A's hand-built GAMELIB_GENARGS (LH2 item 5).
- mk: reads `ARCH`, never assigns it; `GUESTLIFTER_ARCH` exported (LH2 item 6). A port's `undefine ARCH` is a no-op.
- dispatch.c: `rt_rumble_stop_hook` is optional (weak NULL definition; a port's own definition wins). Ports without
  rumble (port C, port D) link without a stub (LH3 blocker A).
- sym.py: modules, bases and exefs from the port's guestlifter.profile (--profile, $GUESTLIFTER_PROFILE, ./ or ../);
  absent modules skipped; no profile = port A's v021 list (LH3 blocker B). sym.py is a debug CLI, not on the gen path.
- fnprof.c: `<PREFIX>_FNPROF_WATCH=<addr>:*` (any x1) and an x0-x3 + pointee dump, from port D 66599be (LH3 item D).
- Tests: tests/test_vendor.sh, test_mk.sh, test_weak.sh, test_sym.py in `make test`.
- Port impact on re-vendor: port A's GAMELIB_ID hashes the pin lines of guestlifter/, include/ and src/, so it changes
  once (dispatch.c, fnprof.c, sym.py, hooks.h comment); the generated C does not. Regen class for port A 90dbc0c
  (LH2 tree) re-vendored to 0.1.1: identical, x86 lazy-vl and aarch64 lazy.
- Ports on 0.1.0: port A (LH2, 2026-11-14): vendored with tools/vendor.sh, guestlifter.profile pins the v021 values;
  regen identical to 267d7b0 (x86 lazy-vl, aarch64 lazy), x86 RADV + Dragon Q6A Turnip smokes pass. Library feedback from the cut-over (check.sh vs __pycache__, contract-check
  include dir, `names` module name, PREEMPT override, pinned-args export, ARCH assignment, MSYS2 python3):
  proposals/guest-lifter/lh2-port A-feedback-20261114.md. Next: LH3 (port C + port D cut-over, port A flips).

## 0.1.0 (LH1, 2026-11-14, local) - CONTRACTS r1, GUESTLIFTER_ABI 1
One commit per feature, each from a landed port commit. Library defaults = the union; the v021 value of each key
is kept so a port's cut-over can first prove its old tree byte for byte.
- jtemu replaces Unicorn on the gen path (port A cc98ec6 + d6e8799, jtemu md5 89111041). Goldens unchanged.
- libsig / llm_names (opt-in, local TSVs; port A c565f7b + 87d5f8a). Goldens unchanged.
- adr_table = on (port D b28e459 + 1f85302, 12-insn windows). Golden f04 re-blessed (ADR byte table resolves).
- jt_window = 48 (port H ae360b5). New fixture f10_jt_window.
- lifter pair / CAS / CASP, mod0_seeds = skip (port A 4184fdb). cpu.h +35 lines = ABI 1. Golden f06 re-blessed.
- preempt = entry | loop_edge (port A 267d7b0, port C 114d8f1). Default entry; tests/test_preempt.py.
Expected regen classes when a port takes the defaults: adr_table on = emit (SDK musl vfprintf tables become labels);
jt_window 48 = emit where a guarded switch resolves; mod0_seeds skip = -1 junk function per module (f_<base>), chunk
shift; lifter pair = emit only in games with LDXP/STXP/CAS (port H); jtemu, names off, preempt entry = identical.
Regen class for port A v021-int 267d7b0 with tests/profiles/port A.profile (v021 values): identical, x86 lazy-vl and
aarch64 lazy (the LH1 proof).

## 0.0.1 (LH0, 2026-11-14, local)
- Import of the port A v021 a2e9f9d lifter, CPU headers, dispatch.c and fnprof.c, byte for byte.
- profile.py (guestlifter.profile r0), mk/guestlifter.mk, hooks.h (contract only), vendor/check/regen-diff tools.
- Golden generated-C tests: 9 fixtures x 3 configs (x86-lazy-vl, a64-lazy, x86-mem).
- Regen class for port A v021: identical (the LH0 proof).
