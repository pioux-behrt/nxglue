# guest-lifter CONTRACTS

What a port gets from guest-lifter, what it must provide, and the file formats between them, as they stand today
(history: git and CHANGES.md). `GUESTLIFTER_ABI` is 2 (`include/guestlifter/hooks.h`): it steps on a change to the Cpu
layout or to a hook signature, and that needs a maintainer's review. Sections 1-7 are the base contract; the sections
labelled r3 to r17 after them each cover one area (their labels stay because code comments cite them: "CONTRACTS r13").

## 1. What a port gets
- **The generator** `guestlifter/gen.py` with lifter.py, reglocal.py, simd_c.py, jtemu.py, gl_names.py, analyze.py, nso.py
  and coldmark.py. Python deps: capstone and lz4 only (no Unicorn on the gen path).
  It reads one NSO module and writes `<gen>/<module>/`: the chunk files `<module>_NNN.c`, `<module>_table.c`
  (`<module>_fn_addrs[]`, `<module>_fn_ptrs[]`, `<module>_fn_count`), `regs.txt`, and also `cold.txt` (with gencold)
  and `<module>_guest_syms.tsv` (with guest_syms), and `preempt.txt` (with preempt = loop_edge). The output is local
  only: it is game-derived.
- **The CPU headers** in `include/guestlifter/`: cpu.h (the `Cpu` struct, flags, `GuestFn`, `FN_ENTER`, the
  exclusive monitor), cpu_local.h (regs lazy/strict), simd.h and simd_fp.h (the portable C SIMD path and the asm
  path), and hooks.h (this contract in C).
- **The runtime** `src/dispatch.c` (`rt_dispatch`, `rt_udf`, `rt_brk`, guest-address lookup, HLE table, fault
  report) and `src/fnprof.c` (the function-entry profiler). Compile both with the port's runtime include path.
- **Make rules** `mk/guestlifter.mk` (section 4) and the tools `check.sh`, `regen-diff.sh` and `vendor.sh`.
- **Sym tool** `guestlifter/sym.py` (address -> function name). Since 0.1.1 it reads the modules and exefs from the
  port's profile (without one: the v021 import's list).

## 2. What a port provides (hooks.h)
- Generated code calls `rt_dispatch`, `rt_udf` and `rt_brk` (guest-lifter), `fnprof_hit` and `g_fnprof`
  (guest-lifter), `rt_svc` (port or sys-host), and `rt_ticks` (port).
- dispatch.c and fnprof.c call these port functions:
  - `ct_env(suffix)`: the port's `<PREFIX>_<suffix>` knob
  - `kernel_current_cpu`, `kernel_preempt_point`, `kernel_gate_reenter`, `rt_unwind_point`, `rt_rumble_stop_hook`
  - optional (weak, may be left undefined): `rt_thread_name_hook(const char *name)`, called with "watch" for the debug watch thread
  - `loader_find_symbol`, `loader_symbol_at`, `loader_module`, `g_modules` / `g_nmodules`
  - `plat_commit`, `plat_protect`, `plat_symbol`, `plat_print_backtrace`, `plat_fatal_notice`, `plat_crash_handler_install`
  - `gamelib_tables()` (gamelib.h), the `hle_impls` section (hle.h), and `LOG` / `FATAL` (rt.h)
- `ct_env` comes from this header and the `plat_*` names from core/rt compat
  `nxglue_platform_names.h`; ports keep no ct_env.h / platform.h (core/port CONTRACTS 2.3).
- The runtime's dispatch.c and fnprof.c include the port headers `ct_env.h`, `gamelib.h`, `hle.h`,
  `platform.h` and `rt.h` by name. `make contract-check PORT=<tree>` compiles them with
  `-include hooks.h` against those headers, so any drift in a declaration fails to compile.
- The memory model: guest addresses are host addresses (identity map, reserved by the port's
  loader). Generated code reads and writes memory directly.

## 3. guestlifter.profile
The port commits `guestlifter.profile` in its root. The format is one `key = value` per line; `#` starts a comment;
unknown keys and unknown values are errors (`glgen profile <profile> check`, what the mk runs; make profile-test).

| key | default | values | meaning |
|---|---|---|---|
| prefix | required | `[A-Z][A-Z0-9_]*` | env prefix (MYPORT) |
| modules | required | `name@0xBASE ...` | modules to lift and their load addresses |
| exefs | extracted/exefs | path | folder that holds the module files (the user's own dump) |
| hle | (none) | path | HLE symbol list |
| hle_modules | (none) | module names | modules that get `--hle` (for example `sdk main`) |
| patches | tools/game_patches.tsv | `none` or a path (.tsv; .py) | the port's instruction patches: the data form (guestlifter/patchdata.py) glgen reads, or `none`; a `.py` `PATCHES_BY_BUILD` module works only with `GUESTLIFTER_GENERATOR=py` (P3, 11-21) |
| regs | lazy | mem lazy strict | guest registers in the Cpu struct or in C locals |
| vlocal | auto | auto 0 1 | vl3; auto = Linux x86_64 and regs != mem |
| simd | auto | auto asm c | auto = asm on aarch64, otherwise c |
| gencold | 3000 | integer, 0 = off | cold-giant rule (optnone above N lines) |
| gencold_keep | (none) | path | guest addresses kept hot |
| coldmode | optnone | optnone licm | how a marked giant compiles: -O0, or GENOPT with LICM promotion off through tools/coldcc.sh (capped, optnone fallback); generated C is the same |
| ret_regs | 8 | integer | x0..x(N-1) stored at a return |
| guest_syms | on | on off | f_<name>__<addr> names from the module's own symbols |
| fnprof | off | on off | on: every lifted function has the entry check (complete `<PREFIX>_FNPROF` counts); off: leaves (no call, no jump out, no back edge) have none |
| preempt | entry | entry lean loop_edge | core-gate preemption points: function entries + SVCs, or also every loop back edge (LOOP_EDGE; +8% game-thread CPU on the canary, so opt-in). lean: entry checks only in functions that leave without returning or loop without calling; a function that calls checks at its back edges only (research/lifted-overhead-20261202.md) |
| barrier | off | off | reserved: arm64, all (LH6; arm64 on once an arm64 board soak agrees) |
| jt_window | 64 | integer | jump-table guard scan, instructions back from the br (16 = v021; 48 = 0.1.x). A guard more than 16 back that gives a one-target table, or whose compare register is not read before the br, labels that br `all` |
| adr_table | on | on off | an ADR that is a compact jump table's base is a label, not an entry (off = v021) |
| adr_window | 48 | integer | the compact-table ADR->ADD and ADD->BR windows, instructions (12 = v021 / 0.1.x). Not read by arch = a32 |
| mod0_seeds | skip | skip keep | RELATIVE addends inside the MOD0 header are not function seeds (keep = v021) |
| libsig | (none) | path, `{module}` = module name | local libsig TSV (address table from the user's dump; never committed) |
| module_alias | (none) | `alias=target ...` | the alias module is a byte copy of the target except rodata (checked at gen time): it is not lifted, mapped as data only, its init/fini never run |
| llm_names | (none) | path, `{module}` = module name | local model-guess TSV (never committed); ranks below libsig |
| sdk_bind, sdk_bind_deny, sdk_prune, prune_keep | off, (none), 0, (none) | see "## r9" | SDK binding |

Library defaults are the union features (jt_window 64, adr_window 48, adr_table on, mod0_seeds skip). A port whose cut-over must
first prove "old tree, byte for byte" sets the v021 values, as `tests/profiles/ref-a64.profile` does; the cut-over
then flips them one commit at a time with the regen class named in CHANGES.md.

Tests use the reference profile `tests/profiles/ref-a64.profile`.

## 4. Make rules (mk/guestlifter.mk)
- Inputs:
  - `GUESTLIFTER_ROOT` (default `third_party/guest-lifter`), `GUESTLIFTER_PROFILE`, `GUESTLIFTER_PY`
  - `GUESTLIFTER_GENERATOR` = `glgen` (default: the C++ generator, `GUESTLIFTER_GLGEN`, from
    `$(NXGLUE_SDK_HOST)/tools/glgen/glgen` or built by the mk from `GUESTLIFTER_GLGEN_DIR` (modules/guest-lifter/glgen in the monorepo, `glgen/` of an SDK bundle) with `GUESTLIFTER_CXX`) or `py` (gen.py, retired;
    still what EXEC=native, libsig and llm_names need until glgen has them). arch = a32: `glgen a32` (glgen/a32, the
    byte-identical port of gen32.py), `py` = gen32.py.
  - `GUESTLIFTER_TOOL`: the glgen that reads the profile (`glgen profile`) and checks `module_alias`
    (`glgen modalias`): `GUESTLIFTER_GLGEN` when it has the profile reader, else `build/guestlifter/glgen`, built at
    parse time when missing (tools/glgen-local.sh). A build of the A64 path runs no Python.
  - `ARCH` and `PLATFORM` (default: the host). The mk reads ARCH and never assigns it (0.1.1).
  - `REGS`, `VLOCAL`, `GENCOLD`, `GENCOLD_KEEP` and `PREEMPT` (override the profile; PREEMPT since 0.1.1); `COLDMODE` (b3)
  - `GUESTLIFTER_JOBS` and `GUESTLIFTER_GEN`
- Targets:
  - `guestlifter-gen`: every profile module present under exefs, through the generator, with `--patches <tsv>` or
    `--no-patches` (py with a .py table: its directory on PYTHONPATH). Same generated C from glgen and py.
  - `guestlifter-glgen`: build `build/guestlifter/glgen` (what guestlifter-gen depends on without an SDK bundle)
- Default goal: the mk's first target is `guestlifter-gen`, so a port Makefile that includes it before its own `all:`
  must set `.DEFAULT_GOAL := all` (the A32 port does), or a plain `make` only regenerates.
  - `guestlifter-check`: runs check.sh on the port
  - `guestlifter-info`
- Exported variables:
  - `GUESTLIFTER_CFLAGS` (`-I…/include/guestlifter`), `GUESTLIFTER_RT_SRCS` and `GUESTLIFTER_GAMELIB_SRCS`
  - `GUESTLIFTER_GEN`, `GUESTLIFTER_REGS`, `GUESTLIFTER_VLOCAL`, `GUESTLIFTER_SIMD`, `GUESTLIFTER_PREFIX` and
    `GUESTLIFTER_MODULES`; since 0.1.1 also `GUESTLIFTER_ARCH`, `GUESTLIFTER_PREEMPT` and `GUESTLIFTER_PIN_GENARGS`
    (the profile's pinned gen.py arguments that differ from gen.py's defaults: adr_table, jt_window, mod0_seeds,
    guest_syms, ret_regs, preempt; for an install-time build, next to the port's own --hle / --regs)
  - `GUESTLIFTER_COLDMODE` and `GUESTLIFTER_GEN_CC(<cc>,<flags>,<src>,<out>,<log>)` (b3): the compile command for one
    generated file; the port keeps its own rule and hashes the mode into GAMELIB_ID
- The output folder name is the same as the v021 import's: `generated[-<cross arch>][-<regs>[-vl]]`.
- GAMELIB_ID names the generator that makes the C: with glgen (a64) `GUESTLIFTER_GAMELIB_SRCS` lists glgen's sources (GUESTLIFTER_GLGEN_DIR), not the Python generator.
- GAMELIB_ID: the port hashes `$(GUESTLIFTER_GAMELIB_SRCS)` plus its own files (patches, hle list, gamelib.h,
  flags, `<gen>/*/cold.txt`, `<gen>/*/preempt.txt`). preempt.txt exists only with preempt = loop_edge; the port's
  build checks it against its setting, as the v021-int import 267d7b0 does with regs.txt. Every port's id changes once, at its cut-over.

## 5. Pinning (vendor by hash)
- `tools/vendor.sh <port>` copies the shipped files (`tools/shipped.sh`) into `<port>/third_party/guest-lifter/`.
  It then writes `<port>/third_party/guest-lifter.pin`: a `version` line, a `commit` line, and `sha256  path` for
  each file.
- The guest-lifter checkout must be clean. `GUESTLIFTER_DIRTY_OK=1` allows a dirty checkout, for test copies only.
- `tools/check.sh <port>` exits 1 on a vendored file that was edited, is missing, or is not in the pin. It warns when
  `~/guest-lifter` main is newer than the pin.
- Never edit vendored files. Change guest-lifter (prop/<port>/<topic> + proposals/guest-lifter/ note), then vendor
  again.
- In the library itself, `MANIFEST.sha256` records each shipped imported file's sha256 and origin, and `make check`
  verifies it. A commit that changes one of those files also updates its line.

## 6. Tests and gates
- `make test` runs the manifest check, the profile tests, and the golden generated-C tests on glgen
  (`tests/test_glgen.sh`, in `make test-native`, no Python):
  - The fixtures `tests/fixtures/f*.s` are our own assembly; their NSOs are committed in `tests/fixtures/nso/` as *.nsofx (not .nso: the deny path rule for real NSOs stays without exceptions) (built
    once by `tests/mknso.py`, a developer tool; rebuild them only when a fixture changes).
  - Each fixture runs in 4 configs. The output must match `tests/golden/` byte for byte and pass `clang -fsyntax-only`
    for its target.
  - An intended change re-blesses the goldens (`make bless`) in the same commit. The commit message names the
    changed fixtures.
- `make proof PORT= PROFILE= BASE= OUT= [ARCH=]` regenerates a port through guest-lifter, then classifies the result
  against the port's own gen with `tools/regen-diff.sh`: identical / tables-only / emit.
- `make test` also runs tests/glgen_unit.cpp (jtemu and lifter units on hand-written words), tests/test_names.py
  (libsig/llm ranking on a fixture with hand-written TSVs of its own addresses; gen.py until glgen has `--names`) and
  the preempt part of tests/test_glgen.sh (loop_edge = golden with the back-edge barrier swapped, nothing else).
- The `tests/oracle/` tests (Unicorn oracle: jt_oracle.py, test_lift.py, test_simd.py, vl_difftest) are local only and
  print SKIP without Unicorn. Their paths still expect the import port's tools/ layout except jt_oracle.py; T1 runs are open.

## 7. Open
- hooks.h as the one include of dispatch.c and fnprof.c, with the prefix from the profile.
- `make check` lists shipped files that are not in MANIFEST.
- Remaining fixtures: vlocal-specific, a run-time-pointer table, MOD0 relocations (mknso needs RELA), barrier forms.
- The store-barrier mark interface (`guestlifter_wb_mark` or a shared bitmap) is defined as a contract with gfx-host.
- The four-layer folder split (README "Layers"): the AArch32 front end (section r4)
  and its runtime layer (section r5) have their own folders; the rest of the split is open.

## r3. NCE (native code execution)
- Section 1 adds `src/nce/` (nce.h, nce.c, nce_a64.S): aarch64 Linux only, compiled into a port's runtime only
  with mk `EXEC=native` (`GUESTLIFTER_NCE_SRCS`, `-DGUESTLIFTER_NCE=1 -Isrc/nce` in `GUESTLIFTER_CFLAGS`). The lifted
  library is built whole either way (O3); native is opt-in per port and per run (O4: `<PREFIX>_EXEC=native`).
- Section 2 (hooks.h) adds, under `GUESTLIFTER_NCE`: guest-lifter provides `rt_hle_call(Cpu *, slot)` (also used by
  the lifted path, every build), `rt_hook_call(Cpu *, id)`, `rt_hook_register(addr, fn, name)`, `rt_hook_reset()`,
  `rt_override_count()` / `rt_override_get()`, `__thread int rt_native_thread`, `uint64_t rt_nce_return`; the port
  provides `rt_kick_point(void)` (preemption + unwind safe point; src/nce has a weak no-op), sets
  `rt_native_thread` for its native threads and `rt_nce_return` after patching, places islands and the HLE island,
  and installs SIGTRAP (`nce_trap`), SIGSYS (`nce_late_svc`) and the kick signal. No Cpu layout part.
- Section 2 also adds (debug): `int nce_xc_on`, `uint64_t nce_xc_kind[NCE_XC_KINDS]`,
  `uint64_t nce_xc_hle[NCE_XC_HLE_SLOTS]` (nce.h). The port may set `nce_xc_on` before guest threads start and read
  the counters; they are not cleared by the library.
- Section 3 (profile): `exec = lifted|native` (documentation only; ports read their env first), `nce_lift` (per-
  function fallback list), `nce_svc_simd = full|aapcs`.
- Section 4 (mk): `EXEC`, the `-nce` gen folder suffix, gen.py `--nce-table` (writes `<module>_nce.c`).

## r4. The a32 frontend
- Section 1 adds **the a32 generator** `guestlifter/a32/gen32.py` with lift32.py (A32 integer, multiply, media,
  load/store, exclusives, cp15 TLS), vfp32.py (VFP / NEON / AES / SHA lowering on capstone's decode), nso32.py (32-bit
  NSO: ELF32 dynamic table, Elf32_Sym, REL relocations) and guestsyms32.py (f_<name>__<addr> names). It shares
  `guestlifter/coldmark.py` (the same file the a64 path uses). Python deps: capstone and lz4 (Unicorn only in the
  optional oracle `tests/oracle/test_lift32.py`). Output per module: `<module>_NNN.c`, `<module>_table.c`
  (`<module>_fn_addrs[]` as uint32_t, `<module>_fn_ptrs[]` as GuestFn32, `<module>_fn_count`), `regs.txt` (mem),
  `cold.txt` (with gencold), `<module>_guest_syms.tsv` (with guest_syms). The output is the same C for every host:
  `generated/` and `generated-aarch64/` are byte-identical. It is local only (game-derived).
- Section 1 adds **the A32 CPU headers** in `include/guestlifter/a32/`: cpu32.h (the helpers generated code uses:
  flags, conditions, shifts, saturation, LD/ST through GP(), the exclusive monitor, RT32_SETJMP), cpu32_state.h (the
  `Cpu32` register file: r0-r14 at 0, nzcv 64, q 68, ge 72, pc 76, tpidruro 80, tpidrurw 84, fpscr 88, excl 92/96,
  thread 104, the VFP/NEON file at 256; `GuestFn32`; the rt32_* calls), guest32.h (`GP` / `G2H` / `H2G`, identity: the
  guest's 4 GB window at host address 0) and crypto32.h.
- Section 2 for a32: generated code calls `rt32_dispatch`, `rt32_svc`, `rt32_brk`, `rt32_udf`, `rt_ticks`,
  `rt32_setjmp_begin` (RT32_SETJMP) and `hle_<symbol>(Cpu32 *)` for every `--hle` name it finds in a module. **The
  port provides all of them** in r4: the A32 runtime layer (dispatch32, HLE32 binding table, sjlj32, the SDK division
  helpers) stays in the port, with the port's kernel, loader and HLE (the port's runtime/a32/). `src/dispatch.c` and
  `src/fnprof.c` are AArch64 only (`GUESTLIFTER_RT_SRCS` is empty for a32).
- Section 3 adds `arch` = `a64` (default) | `a32`. An a32 profile may give only arch, prefix, modules, exefs, hle,
  hle_modules, regs, gencold, gencold_keep and guest_syms; regs defaults to and must be `mem`; any other key is an
  error (a value the a32 frontend would ignore is never written down). Reference profile `tests/profiles/ref-a32.profile`.
- Section 4: with arch = a32, `guestlifter-gen` runs gen32.py (`--hle` for hle_modules, `--cold-lines` / `--cold-keep`,
  `--no-guest-syms`); `GUESTLIFTER_GUEST_ARCH` = a32; `GUESTLIFTER_CFLAGS` = `-I…/include/guestlifter/a32`;
  `GUESTLIFTER_GAMELIB_SRCS` = the a32 gen files + coldmark.py + the a32 headers + the profile; `GUESTLIFTER_VLOCAL` 0,
  `GUESTLIFTER_SIMD` none; `REGS` other than mem and `EXEC=native` are errors. The folder name is unchanged
  (`generated[-<cross arch>]`).
- **Limits of the a32 frontend (behaviour kept exactly from the A32 port):**
  - `--regs mem` only: guest registers live in the Cpu32 struct; no lazy/strict, no vl3, no IPA masks, no hot-text.
  - **No Thumb.** Every function is decoded as A32. `blx <imm>` (interworking into Thumb) lifts to an `rt32_udf` trap
    (`blx imm (Thumb interworking)`); a FUNC symbol with the Thumb bit is lifted as A32 at the even address. Thumb code
    would be mis-lifted, not refused. A32-only modules (the Switch SDK and the titles we have) never hit this.
  - Function seeds: FUNC symbols, RELATIVE / ABS32 targets in text, init_array, DT_INIT / DT_FINI, bl targets,
    branch targets outside the walked function, `ldr rX, [pc, #i]; add rX, pc, rX` pairs. An `adr rX, <code>` target
    alone is **not** a seed (golden a01_core: fx_indirect is not lifted; a call through it is rt32_dispatch's
    "no function" FATAL).
  - Jump tables: `add pc, pc, rM, lsl #2` (a run of b) and `ldr pc, [pc, rM, lsl #2]`, sized from the guarding cmp or a
    masked index; a computed `add pc, pc, rN` elsewhere is not followed (the SDK's unrolled division helpers are HLE'd
    by name for that reason: the port's hle list).
  - No NCE (EXEC=native is AArch64 only), no preempt = loop_edge, no jtemu (A32 jump tables are decoded statically).
  - Unsupported encodings become `rt32_udf(c, pc)` traps with the reason in a comment (gen32 prints the counts).
- Tests: `tests/test_golden32.py` (fixture `tests/fixtures/a32/a01_core.s`, our own assembly, built by
  `tests/mknso32.py`; configs `mem` = the A32 port's values, `mem-nosyms-cold10`; syntax check for x86_64 and aarch64 hosts) in
  `make test` / `make bless`; `tests/oracle/test_lift32.py` (Unicorn differential, random encodings, SKIP without
  Unicorn). No fn-difftest arms: the difftest compares a lifted form against the `--regs mem` form, and mem is the
  only a32 form.
- Open: lazy regs for a32, Thumb. The A32 runtime layer is in `src/a32/` (section r5).

## r5. The A32 runtime layer in src/a32
- Section 1 adds **`src/a32/`**, compiled into an arch = a32 port's runtime (mk `GUESTLIFTER_RT_SRCS`):
  - `dispatch32.c`: the A32 function table (one slot per instruction over the game text, filled at first call;
    `rt32_dispatch` always tail-calls), the HLE32 slot table at HLE_BASE + 16 * i (`hle32_register`,
    `hle32_lookup_impl` over the `hle32_impls` section, `hle_slot_name`), `guest_call32` / `guest_call32_args`,
    `rt32_udf`, `rt32_brk`, `rt32_print_guest_chain` (lr, then the r11 frame records), `dispatch32_init` /
    `dispatch32_lookup`. Knob `<PREFIX>_HLE_SKIP` through ct_env.
  - `hle32.h`: HLE32_FUNC (bind a mangled A32 symbol to a host function on the Cpu32), HA_STACK / HA_PTR / HA_RET64
    (AAPCS32 arguments), HLE32_VIA64 (run an AArch64 HLE body on the first n words: plain-data bodies only).
  - `sjlj32.c`: RT32_SETJMP's record (`rt32_setjmp_begin`), the `longjmp` binding + `hle_longjmp` (host longjmp into the
    lifted caller's frame), and `__cxa_throw` = FATAL with the guest chain (guest C++ exceptions are not supported).
  - `divide32.c`: `hle___udivsi3`, `hle___aeabi_uidiv`, `hle___umodsi3`, `hle___udivmodsi4` (division by zero gives 0 /
    the dividend, as the SDK's __aeabi_idiv0 does).
  - `svc32.c`: `rt32_svc`, the 32-bit Horizon SVC ABI over the port's AArch64 rt_svc: r0-r7 into x0-x7 of the thread's
    Cpu (kernel_current_cpu), the register pairs and moved arguments of 0x08 0x0B 0x0F 0x18 0x1C 0x29 0x34 0x43 0x44
    0x5F 0x70, and the second results back (0x0E 0x1E 0x25 0x29 0x40 0x45 0x70 and the r1 list). An SVC not listed passes
    r0-r7 and returns r0 only; a new SVC with 64-bit or moved arguments needs a line there (tests/a32rt).
  - `fnprof32.c`: `<PREFIX>_A32_WATCH` / `_A32_WATCH_MAX` / `_A32_MEMWATCH` (debug entry watches), called from
    src/fnprof.c's fnprof_hit only when one is set (`fnprof32_on`).
  - `hle32_symbols.txt`: the generic SDK hle list those bodies implement (longjmp, __udivsi3, __umodsi3, __udivmodsi4);
    a profile's `hle =` points at it (mk `GUESTLIFTER_A32_HLE`; `hle = lib:src/a32/hle32_symbols.txt` names it under
    GUESTLIFTER_ROOT, for a port that builds from the library checkout) or at a port list that starts with these names.
- `src/dispatch.c` / `src/fnprof.c` with `-DGUESTLIFTER_A32=1`: the A32 HLE slots are dispatch32's (dispatch.c's own
  hle_slot_name is left out), the fatal trace prints the Cpu32 (r0-r15, pc with the last host call's name, the r11
  chain), and fnprof_hit calls fnprof32_hit. The AArch64 HLE table, guest_call and the watchpoint stay (an a32 port's
  HLE32_VIA64 bodies and host code use them). Without the define both files are unchanged.
- Section 2 for a32 (hooks.h `#ifdef GUESTLIFTER_A32`): **guest-lifter provides** rt32_dispatch, rt32_udf, rt32_brk,
  rt32_svc, rt32_setjmp_begin and the hle_ bodies of hle32_symbols.txt. **The port provides** section 2's list (ct_env,
  kernel_current_cpu = the thread's AArch64-shaped Cpu the SVC handlers read, kernel_gate_reenter, rt_unwind_point,
  loader_*, plat_*, gamelib_tables, LOG / FATAL), plus `kernel_current_cpu32()`, `rt_svc(Cpu *, imm, pc)`, `rt_ticks`,
  rt.h's `GUEST_LO` / `GUEST_HI` (the guest window, identity at host 0: guest32.h) and `HLE_BASE` / `HLE_SIZE`, a 32-bit
  loader that binds imports with `hle32_register(name, hle32_lookup_impl(name))`, threads with a Cpu32 + Cpu each, and
  its own HLE32_FUNC bindings (services, NVN). Optional, weak NULL: `rt32_hle_trace_hook(Cpu32 *, name)` before every
  HLE call (for example an NVN object-size log).
- Section 4: `GUESTLIFTER_RT_SRCS` (a32) = src/dispatch.c src/fnprof.c src/a32/{dispatch32,sjlj32,divide32,svc32,
  fnprof32}.c; `GUESTLIFTER_RT_CFLAGS` = empty (a64) | `-I include/guestlifter -I src/a32 -DGUESTLIFTER_A32=1` (a32),
  added by the port after its runtime include path to the runtime's flags, never to generated code's;
  `GUESTLIFTER_A32_HLE` = src/a32/hle32_symbols.txt.
- Stays in the port: the kernel (threads, SVC handlers, the AArch64 Cpu view per thread), the loader and the 4 GB guest
  window reservation, the HLE bindings (services, NVN, applets), nvn_sizes-style bring-up tools. In the AArch64 ports
  these are port code too; they move with the kernel / loader when that layer becomes a library (nxglue, open).
- Tests: `tests/a32rt/test_a32rt.sh` (make test): svc32 pairs and results, divide32 incl. division by zero, RT32_SETJMP +
  longjmp on a stub port (tests/a32rt/port/rt.h). `make contract-check32 PORT=<a32 port>` (r21: folded into contract-check) compiles src/dispatch.c,
  src/fnprof.c and src/a32/*.c with hooks.h against the port's headers.
- Open: base-offset guest window (guest32.h GP for macOS / Windows) also needs the AArch64 cpu.h LD/ST host macros through
  GP (a cpu.h change: every port's GAMELIB_ID); `guestlifter_env` instead of ct_env (LH1 open item, both arches).

## r7. tools/gamebuild: the game code builder as a child process
- Section 1 adds **`tools/gamebuild/`** (gamebuild.c, sha256.h; `make gamebuild` -> build/gamebuild): one executable
  that runs the generator per module, compiles every unit and links `<out>`, then writes `<out>.id` (the commit mark,
  last). A port never links it; its setup (sys-host setup engine, EXEC phase `code`) or a developer runs it.
- **Command line:** `gamebuild --profile <gamebuild.profile> --dump <dir> --work <dir> --out <lib> --id <GAMELIB_ID>
  [--jobs N|auto|quiet|fastest] [--target <triple>] [--cpu-level v2|v3] [--builder <dir>] [--resume] [--progress <name>]
  [--debug none|lines|full] [--keep-work]`. `--pack <dir>` is reserved (device pack: exit 3).
  The dump is read in place (`<dump>/<exefs>/<module>`), never copied or written.
- **Exit codes:** 0 ok, 2 stopped (SIGTERM / SIGINT / SIGHUP, or the parent died: objects kept), 3 input problem, 4 tool
  missing (generator, compiler, entry, headers), 5 build failed (generator, compile or link), 6 out of space, 7 not
  enough memory (MemAvailable under the profile's `ram_floor_mb`).
- **Build profile** `gamebuild.profile` (written by `make guestlifter-gamebuild-profile`, mk/gamebuild.mk, from the
  port's guestlifter.profile + the port's GAMELIB_ID, flags and files). `key = value`, `#` comments, unknown keys are
  errors, first key `gamebuild = 1`. Relative paths are the profile folder's; `{here}` = that folder, `{builder}` = the
  builder folder (`--builder`, `NXGLUE_DEBUG_TEST=gamebuild.builder`, else the folder above the tool when it has `zig/` or `zig.tar.xz`). Packed compiler: with no `cc` key and no `{builder}/zig/zig`, `{builder}/zig.tar.xz` is unpacked into `<work>/zig` when the build starts (kept for a `--resume` of the same archive; deleted with the work folder; needs `xz` or a `tar -J`); the object cache knows it by the archive. Shared compiler store (zig-store, owner 12-05): before that, the archive is unpacked ONCE per machine into a store every port shares (`--toolchains <dir>`, `NXGLUE_DEBUG_TEST=gamebuild.toolchains`, `none` = off; default `<builder>/toolchains` for a builder folder named `.nxbuilder`, else `${XDG_DATA_HOME:-~/.local/share}/nxglue/toolchains`, macOS `~/Library/Application Support/nxglue/toolchains`): entry `zig-<VERSION zig>-<host>-<16 hex of the archive sha256>/` with `.nxglue-toolchain` (full sha256), installed under `.locks/<key>.lock` (flock) via `.tmp-<key>-<pid>` + rename, held shared while a build runs; `refs/<16 hex of the data folder>` names the entry a finished build used; after a finished build refs of data folders that are gone are dropped and entries no ref names and no build holds are removed. Store not makeable / writable / full / unpack there fails: the work-folder unpack above. Progress notes `zig=store` (+ `zig_unpack_ms` on the install). No ABI.
  | key | meaning |
  |---|---|
  | id | GAMELIB_ID the library is built for (must equal `--id`) |
  | lib | library file name |
  | modules | `name@0xBASE ...` in the library's table order (-DGAMELIB_MODULES for the entry) |
  | optional | modules a dump may lack (for example subsdk0) |
  | hle_modules, hle | modules that get `--hle <hle>` |
  | genargs | the gen.py arguments (mk: GL_GENARGS minus --jobs and --cold-keep) |
  | generator | command words (a frozen generator, or `python3 .../gen.py`) |
  | cc | compiler words (default `{builder}/zig/zig cc`; zig gets `-target`, -g0 and `-march=` as `-mcpu=`) |
  | target | default target triple (default: the tool's host) |
  | cflags, cflags_v2, cflags_v3 | generated-code flags; the CPU level's are added with `--cpu-level` |
  | include | header folders (-I) |
  | entry | the port's entry file (compiled last with -DGAMELIB_ID and -DGAMELIB_MODULES) |
  | link | link flags (`-shared -fuse-ld=lld`) |
  | ram_per_job_mb, ram_floor_mb, work_mb, lib_mb | guards (defaults 1024, 1536 + a job, 1024, 128) |
  | c_bytes, weights | progress hints: C bytes before the generator has counted, per-module generator shares |
  `coldmode = licm` is refused for now (it needs tools/coldcc.sh per unit).
- **Progress protocol** on `--progress <name>` (setup design §5.2; windows-android plan P3: a pipe named on the command line on every OS: POSIX a FIFO path, Windows `\\.\pipe\...`, the caller makes it and reads it; a plain file works too (tests); a name that can't be opened = a log line and no progress, the build still runs; no fd is inherited for it), one event per line, tab-separated, `nxp 1` first;
  readers ignore unknown events and unknown `key=value` words:
  `phase <id> <label>` (read, compile, link) · `step <text>` · `total units=N bytes=B final=0|1` (B is an estimate
  while final=0) · `done units=N bytes=B running=R permille=P gen=G` (bytes include the running units' share,
  min(elapsed x rate, 0.9 x size); permille is the tool's own monotone fraction of the code phase: 0.15 generator +
  0.80 compile + link) · `note k=v ...` (jobs, cores, mem_mb, passive, temp, free_mb, mem_low, resume) · `log <path>` ·
  `fail <phase> <text>` · `stopped kept=N seconds=S` · `ok lib=<path> seconds=S read=S compile=S link=S units=N
  reused=N jobs=N`. A line at least every 10 s while running.
  Code facts for the setup's details view (owner 12-10): `isa triple=<t> cpu=<words>` once (the target triple and the
  -mcpu/-march/-mtune words as the compiler gets them, zig names after the translation; `cpu=default` if none) ·
  `code module=<name> mod_in=B mod_out=B mod_units=D/N out=B`: the module a compile last started for (`-` and zeros
  before the first), its code in the dump (the NSO text segment size, the file size if not an NSO), its objects so far
  and its units compiled / known so far, and every object so far (`out`, the entry and SDK thunks too); sent when the
  module or `out` changes (at most every 0.5 s, at least every 10 s while compiling) and once after the entry with the
  final sizes. Readers match keys whole (`out` is not the tail of `mod_out`).
- **Resume:** `<work>/build.key` = hash of the id, genargs, flags, module list, compiler words and size. Each unit keeps
  `obj/<stem>.o` + `obj/<stem>.key` (build key + its C). `--resume` reruns the generator and skips units whose key
  matches; without `--resume`, or with another build key, the work folder's objects are wiped. The work folder must be
  new, empty or carry `.gamebuild-work`; it is deleted after success (`--keep-work` keeps it). Objects are written as
  `<stem>.o.<pid>.part` and renamed.
- **Children:** each runs under `gamebuild --child` (internal): its own process group, PR_SET_PDEATHSIG; stopping sends
  TERM to the group, KILL after 2 s. The tool itself has PR_SET_PDEATHSIG = SIGTERM: a killed app stops the build within
  seconds and the objects stay. (Engine side: PDEATHSIG fires when the spawning *thread* exits; spawn from a thread that
  lives as long as the build.)
- **Guards (device facts, never port or board names):** jobs `auto` = cores, at most 4 on a device-tree SoC without a
  fan cooling device; `quiet` = half the cores; `fastest` = cores; a number = that; all capped by
  (MemAvailable - 1536 MB) / ram_per_job_mb. Under `ram_floor_mb`: exit 7. Disk: work folder >= work_mb, output folder >=
  2 x lib_mb at start, exit 6 under 64 MB during the build. Temperature: the hottest CPU/SoC thermal zone (Wi-Fi,
  battery, NVMe, modem, PMIC, USB zones left out) >= 80 C drops one job, < 70 C gives one back, at most one step per 15 s
  (`NXGLUE_DEBUG_TEST=gamebuild.temp_high` / `_LOW` / `_STEP_S`); under 768 MB MemAvailable no new compile starts until 1536 MB.
- Platforms (windows-android plan P3): one C11 tool on every OS; everything that is not plain C11 is in its own OS
  file `tools/gamebuild/gbos.h` with one back end per OS family, `gbos_posix.c` (Linux, Android, macOS: process groups
  under the `--child` runner, PDEATHSIG, flock, FIFO) or `gbos_win.c` (Windows: one job object per child with
  KILL_ON_JOB_CLOSE, LockFileEx, named pipes, console stop events as SIGTERM). Builder kits per OS
  (`builder.sh <arch> <out> linux|windows|android`): Windows packs the compiler as `zig.zip` (Windows' own tar.exe
  unpacks it; bin/gamebuild.exe), Android adds `sysroot/` (the NDK's bionic headers and API 30 stubs; gamebuild writes
  zig's libc file from `sysroot/libc-aarch64.txt` into the work folder and links `-dynamic` for an `*-android` target).
  The glgen of a Windows / Android kit waits on the runtime-independent demangler (proposal guest-lifter/20261215-glgen-demangler).
- Tests: `tests/test_gamebuild.sh` (make test): fake generator + fake compiler (order, protocol, resume after TERM and
  kill -9, parent death, every exit code, RAM/disk/thermal guards on a fake sysfs) and one real clang compile + link.

## r9. SDK binding: profile keys, --hle repeatable, --hle-keep, --prune reserved, rt_cold_miss
No generated-code change unless one of these arguments is given.
- **Profile keys** (section 3; profile.py `PROFILE_REV 9`):
  | key | default | values | meaning |
  |---|---|---|---|
  | sdk_bind | off | off, auto, families (`util,os.mutex`) | which SDK row families tools/sdkbind may bind (off = nothing changes) |
  | sdk_bind_deny | (none) | families | families never bound for this port |
  | sdk_prune | 0 | 0 1 2 | trap stubs for code only bound functions reach (step S3; 1 / 2 accepted, nothing pruned yet: a make warning says so) |
  | prune_keep | (none) | path | guest addresses never pruned (fnprof / cold-miss logs; the `--cold-keep` shape) |
  `arch = a32` refuses `sdk_bind` and `sdk_prune` (the A32 back end is step S12).
- **gen.py**: `--hle FILE` may be given more than once (the lists are joined; one `--hle` gives the same C as before,
  and the same names twice give the same C: `tests/test_glgen.sh` hlekeep). `--hle-keep FILE` (developer and dual builds): the
  listed names (also in an `--hle` list) keep their lifted body as `hle_<symbol>__lifted(Cpu *)` in the baseline (Cpu
  struct) form beside the thunk call, so the generated thunk can run it when core/rt sets the slot's `skip`
  (`NXGLUE_DEBUG_TEST=sdkbind_skip=<family>`) and the harness can call it by name. Nothing else in the output changes.
  `--prune FILE` / `--prune-keep FILE`: reserved for step S3 (accepted; every function is still emitted; one stderr line).
- **mk/guestlifter.mk**: `GUESTLIFTER_SDKBIND=<sdkbind output folder>` adds that folder's `hle-<module>.txt` as a second
  `--hle` for the module (and `--hle-keep` with `GUESTLIFTER_SDKBIND_KEEP=1`); `GUESTLIFTER_SDKBIND_SRCS` is its
  `thunks.c`, which the port compiles into the game code library. Unset: gen's arguments are unchanged.
- **Hook** `rt_cold_miss(Cpu *, uint64_t addr)` (hooks.h, src/dispatch.c; noreturn): the body of a pruned function's
  trap stub (step S3). Stops naming the address, its symbol, the caller, `sdk_prune = 0` and `prune_keep`. Not called by
  any generated code in r9; cpu.h is unchanged (the stubs will declare it).
- The SDK rows themselves, the thunks and the bind plan are not guest-lifter's: sys-host CONTRACTS 4.9 (rows),
  core/rt CONTRACTS 9 (registration, plan), tools/sdkbind (README: matching, family closure, thunks, plan, report).

## r10. module_alias: one lifted copy of a module that is in the dump twice
A profile key, default off. Without it no generated C, object or runtime behaviour changes. Use: a port whose dump has the SDK twice (subsdk0 = sdk except 22 rodata
bytes): `module_alias = sdk=subsdk0` drops one of the two 119.7 MB lifts.
- **Why no shared code for the alias:** generated C is position-dependent. ADR/ADRP results, literal loads, branch
  targets, BL return addresses (x30) and function names are absolute guest addresses (guestlifter/lifter.py dp_imm:
  `val = (pc & ~0xFFF) + (imm << 12)` emitted as a constant). Running the target's code for an alias address would
  touch the target's data, not the alias's. So the alias's code is never run at all, which is sound when the alias is
  idle: modules are looked up in profile order, the target comes first and both export the same symbols, so every
  import (the alias's own included) binds to the target, and the alias's text is reachable only from its own init/fini
  and from pointers that only its init could publish.
- **Profile:** `module_alias = <alias>=<target> ...`. Both in `modules`; the target before the alias; a target is not
  itself an alias. `glgen profile <profile> aliases` (= profile.py) prints `alias target` lines.
- **Gen (`guestlifter-gen`, mk/guestlifter.mk):** for an alias, `glgen modalias <alias nso> <target nso>` (= guestlifter/modalias.py)
  checks by sha256: segment layout, bss size, text, data, MOD0 fields, the dynamic table, dynsym and every relocation
  are equal, and rodata differs only outside the dynamic table, dynstr, dynsym, hash, the relocation tables, MOD0 and
  eh_frame. A failure stops `make gen`. On success `<gen>/<alias>/` keeps no `.c` and gets `alias.txt` (the target).
- **mk outputs:** `GUESTLIFTER_ALIASES` (the alias modules), `GUESTLIFTER_LIFTED_MODULES` (`GUESTLIFTER_MODULES` without
  them), `GUESTLIFTER_ALIAS_PAIRS` (`<alias>=<target> ...`);
  mk/gamebuild.mk leaves the aliases out of the build profile's `modules` (and `optional`).
- **Runtime (src/dispatch.c, include/guestlifter/modalias.h):** `const char *gl_module_alias(const char *name)` = the
  target or NULL, from the pairs `gl_module_alias_set(pairs)` handed in before dispatch_init (section r17). dispatch_init accepts a loaded alias with no game code (its target must have code; game code for the
  alias is an error). An entry into an alias's text is a FATAL that names the module and the key.
- **What the port does (section 2):** hand `GUESTLIFTER_ALIAS_PAIRS` to `gl_module_alias_set` before dispatch_init (section r17;
  the nxglue port unit's `.module_aliases`); still load and relocate the alias (its own rodata, data and bss stay mapped); skip its DT_INIT / init_array and fini
  (`gl_module_alias(m->name)`); leave it out of any in-app list of modules to lift; hash the profile into GAMELIB_ID
  (ports already do).

## r8. gamebuild content keys, the kept object cache, glgen
The build profile is `gamebuild = 1` (two optional keys). The behaviour: content keys, and
one shared frozen generator per arch. - **Objects are keyed by content, never by GAMELIB_ID.** Unit key = sha256 of: the compiler identity (sha256 of the
  compiler binary + its `--version` text), the compiler words after the binary (zig: `cc -target <triple>`), every
  flag the unit gets (cflags + the CPU level's + -I folders + the debug flag; the entry also -DGAMELIB_ID and
  -DGAMELIB_MODULES), the set compiler environment variables (CPATH, C_INCLUDE_PATH, CPLUS_INCLUDE_PATH,
  OBJC_INCLUDE_PATH, LIBRARY_PATH, COMPILER_PATH, GCC_EXEC_PREFIX, SOURCE_DATE_EPOCH, CCC_OVERRIDE_OPTIONS, ZIG_LIB_DIR,
  ZIG_LIBC, SDKROOT, MACOSX_DEPLOYMENT_TARGET; with `native` in the flags also this CPU's model and feature lines), the
  unit's compile path and its C. Every compile writes `-MD -MF`; the manifest `man/<unit key>` keeps the headers read
  (a compiler with no -MD file: every file in the include folders). Object key = the unit key + each header's path and
  current sha256. **Generated units no longer get -DGAMELIB_ID** (generated code never reads it; the entry still does,
  so a new id recompiles the entry only). Generated C is compiled by its path relative to the work folder (the tool
  runs there), so objects do not carry the work folder.
- **Object cache** `--cache <dir>` (else `NXGLUE_DEBUG_TEST=gamebuild.cache`, else `<the --out folder>/.nxbuilder/cache`: the port's data
  root, so portable installs keep it next to the game). `--cache none` = inside the work folder (deleted with it, as in section r7
  behaviour). Layout `<cache>/<target>/{obj/xx/<object key>.o, man/xx/<unit key>, lib/xx/<link key>.so}` plus
  `<cache>/compilers.tsv` (compiler identity by device, inode, size, mtime: the 160 MB zig binary is hashed once).
  Objects are hard-linked into `<work>/obj/<stem>.o` (copied across file systems), so `--resume` and a plain rebuild
  both reuse whatever the cache holds; without `--resume` only the work folder is wiped.
- **Link reuse:** link key = compiler identity + words + `link` flags + environment + the objects' keys in link order.
  A kept `lib/<link key>.so` is copied to `<out>` (never hard-linked: the app's library never shares a file with the
  cache) and nothing is linked; else the link runs and its output is kept. The same inputs give a byte-identical
  library either way (test).
- **Prune (LRU by last use = mtime):** after a successful build, newest two libraries kept, then the oldest files not used
  by this run go until the target folder is under `--cache-mb N`, else profile `cache_mb`, else 2 x the bytes this
  build used + 64 MB (one older generation survives a lifter update). Skipped when another build holds
  `<cache>/<target>/.lock`.
- **Profile keys added:** `patches` = the port's game_patches.py (path; passed as `--patches <path>` after genargs; `none`
  = `--no-patches`); `cache_mb` = the prune cap. Only a generator that takes `--patches` (glgen) may get them.
- **Protocol additions** (readers ignore unknown words): `note cache=<dir>|none`, `note cache_mb=N pruned=N`, `ok ...
  linked=0|1` (0 = the library came from the cache). `reused` counts units taken from the cache.
- **The build key** (`<work>/build.key`) loses the id; it now only decides whether a `--resume` keeps the work folder.
- **glgen** (`tools/gamebuild/glgen/`): `glgen [a64] [--patches FILE |
  --no-patches] <gen.py args>`, the C++ generator (modules/guest-lifter/glgen), one native binary per arch (x86_64, aarch64) built by
  `glgen/build.sh <arch> <out> [linux|windows|android]` (`make glgen`; zig c++ 0.17.0, libc++ static; linux: glibc 2.35
  floor, nothing else NEEDED; windows: x86_64-windows-gnu glgen.exe; android: aarch64-linux-android.30). `glgen --version` (= `glgen/BUILD`) names the lifter version, commit and the glgen source hash. FILE is
  the data form (.tsv); a .py table is refused. `glgen a32 <gen32.py args>` runs glgen/a32 in the same binary;
  vfp32 decodes with the vendored capstone 5.0.9 ARM disassembler (glgen/third_party/capstone, BSD-3-Clause, in glgen/NOTICE;
  no a32 port uses gamebuild yet). No Python in it or in the builder folder (check-no-python --strict when present). Profile:
  `generator = {builder}/glgen/glgen a64`, `patches = <file>.tsv | none`.
- Tests: `tests/test_gamebuild.sh` section 13: unchanged rebuild 22/22 reused + byte-identical library; same C under
  other generator arguments reused; one changed unit = 21 reused; other GAMELIB_ID = entry only; other cflags,
  CPU level, compiler binary, target, CPATH = all recompile; LRU prune; `--cache none`; with clang: header change via
  the -MD manifest, relink from kept objects byte-identical.

## r11. gamebuild SDK binding
The build profile is `gamebuild = 1`; six optional keys; without `sdk_bind` (or `off`) the tool is
exactly section r8.
- Keys: `sdk_bind` (off | auto | families, as the lifter profile's), `sdk_bind_deny`, `sdk_keep` (1 = dual build),
  `sdkbind` (command, default `{builder}/bin/sdkbind`), `sdkbind_profile` (the lifter profile sdkbind reads: modules,
  exefs, arch), `sdk_include` (extra -I for thunks.c only: core/rt, sys-host headers).
- Stage 0 (before the generator): `sdkbind --profile <sdkbind_profile> --exefs <dump>/<exefs> --out <work>/sdkbind.local
  --sdk-bind <sdk_bind> [--deny ..] [--keep]`. Exit 5 with the tool's last log line when it fails, 4 when the tool or
  profile is missing; a refused family is not a failure. Outputs (hle-<module>.txt, hle.txt, thunks.c, prune.txt, bind.tsv,
  report.txt) are local to the user's dump: never committed (deny pattern `sdkbind.local/`), rebuilt on every run.
- Content keys: `hle-<module>.txt` is a second `--hle` list for that module's generator (and `--hle-keep` with
  sdk_keep), so a changed plan changes the generated C of the affected units only and their keys with it. `thunks.c` is one
  more unit (`sdkbind_thunks`, compiled with cflags + `sdk_include`, keyed by its C, never unlinked), linked after the
  entry; the link key includes it. The sdk_* settings are part of the build key (resume). An unchanged rebuild reuses
  every unit; another plan recompiles the units whose C changed plus thunks.c.
- Tests: `tests/test_gamebuild.sh` section 14 with `tests/gamebuild/fakesb.sh`.

## r13. The runtime is header-only (stb style)
The port does not compile `src/dispatch.c`, `src/fnprof.c` (+ `src/nce/nce.c`, `src/a32/*.c`) itself.
- The runtime is `include/guestlifter/guestlifter_rt.h`. Public part (every includer): `hooks.h` (the declarations of
  section 2) and `GUESTLIFTER_LIFTER_ID`, `GUESTLIFTER_SDK_VERSION` (from `guestlifter_sdk_id.h`, which an nxglue SDK
  bundle writes next to it; `"source"` in a checkout), `GUESTLIFTER_RT_CONTRACT 13`. Implementation part: the former
  sources, byte for byte, as `include/guestlifter/rt/dispatch_impl.h`, `rt/fnprof_impl.h`, `rt/nce/nce_impl.h` (with
  `GUESTLIFTER_NCE`) and `rt/a32/{dispatch32,sjlj32,divide32,svc32,fnprof32}_impl.h` (with `GUESTLIFTER_A32`), each
  compiled only under `GUESTLIFTER_RT_IMPLEMENTATION` and guarded once. `nce.h` and `hle32.h` moved to `rt/nce/` and
  `rt/a32/` (the include paths below follow them). The file is not named `rt.h` because ports have their own `rt.h` on the
  same include path, which this code includes.
- A port has exactly ONE implementing file, first lines `#define GUESTLIFTER_RT_IMPLEMENTATION` and
  `#include "guestlifter_rt.h"` before any other include, compiled with the flags it compiled dispatch.c / fnprof.c with:
  its runtime include path (the headers of section 2: gamelib.h hle.h rt.h, nxglue_platform_names.h; a32: hle32.h's
  rt.h) + `GUESTLIFTER_CFLAGS` + `GUESTLIFTER_RT_CFLAGS`. The runtime's globals (signal handlers, the dispatch and HLE
  tables, the profiler's atomics) then exist once. G0 rule `lifter-rt-impl` (nxglue `make check`, tools/sdk/lifter_rt_check.sh)
  and the SDK's `sdk-guard` fail a port with zero or two such files once it includes the header.
- The parts are one translation unit now: the a32 dispatcher's file-scope names that were per-file statics next to the a64
  dispatcher's and the profiler's (`FnTable tables ntables g_disp slots`) are renamed to `gl_rt32_*` inside
  `rt/a32/dispatch32_impl.h` by a `#define` block (code text unchanged); the NCE part's weak defaults of `rt_hle_call` /
  `rt_hook_call` are skipped when the dispatcher is in the same TU (`GUESTLIFTER_RT_WITH_DISPATCH`, set by the umbrella;
  the difftest harness, NCE alone, keeps them). With `GUESTLIFTER_NCE` the umbrella defines `_GNU_SOURCE` first and errors
  when a system header came before it.
- mk/guestlifter.mk: `GUESTLIFTER_RT_SRCS` is gone; `GUESTLIFTER_RT_HEADER` = `guestlifter_rt.h`. `GUESTLIFTER_CFLAGS`
  with EXEC=native is `-I<inc>/guestlifter -I<inc>/guestlifter/rt/nce -DGUESTLIFTER_NCE=1`; a32 `GUESTLIFTER_RT_CFLAGS`
  is `-I<inc>/guestlifter -I<inc>/guestlifter/rt/a32 -DGUESTLIFTER_A32=1`; `GUESTLIFTER_A32_HLE` is
  `<inc>/guestlifter/rt/a32/hle32_symbols.txt`. New `GUESTLIFTER_INCDIR` (default `$(GUESTLIFTER_ROOT)/include`; an SDK
  bundle: its `include/`). `GUESTLIFTER_NCE_SRCS` is the one assembly file `src/nce/nce_a64.S` (it cannot be a header);
  an SDK bundle ships it built as `lib/libguestlifter_nce.a` (`GUESTLIFTER_NCE_LIB`, set by the bundle's mk/nxglue.mk).
- A port with its own implementing file has no the rule compiling `GUESTLIFTER_RT_SRCS` (and `GUESTLIFTER_NCE_SRCS`'s .c),
  add the implementing file to its runtime sources, link `GUESTLIFTER_NCE_SRCS` or `GUESTLIFTER_NCE_LIB` with EXEC=native.
- The transition file: `src/guestlifter_rt.c` is
  the library's implementing file (the define + the umbrella include, nothing else) and `GUESTLIFTER_RT_SRCS` names it
  (deprecated): a port's older rule compiles that one file with its runtime include path + GUESTLIFTER_CFLAGS
  (+ GUESTLIFTER_RT_CFLAGS), which makes it that port's one implementing file. A switched port (own implementing file)
  must not list `$(GUESTLIFTER_RT_SRCS)` as well; G0 `lifter-rt-impl` fails it (the runtime twice at link) and counts the
  ports still on the transition file. An SDK bundle has no src/, so the variable is empty there. Both go once no port lists it.
  Also: `guestlifter-gen` fails when the profile's `hle` file is missing for a module in `hle_modules` (the generator would drop a
  missing list silently).
- Proof required before landing: output identical to the separate-TU build (G2), and one G4 ABAB on a
  Mali board (scripts/mali-board.sh, all arms on one board, board named) because the dispatcher is on the hot path and the
  one-TU build lets the compiler inline across the former files.
- Tests: contract-check / contract-check32 (r21: one contract-check) compile the one implementing TU against a port; tests/a32rt includes the three
  A32 parts it tests; tests/test_weak.sh reads rt/dispatch_impl.h; core/rt binders-check compiles the implementation.


## r14. The on-device CPU probe of tools/gamebuild
Options and one file of the builder of sections r7/r8. The default is `--cpu auto` (section r16).
- `gamebuild ... --cpu generic|auto [--cpumap <file>]`. `generic` (default): the profile's cflags as they are (buildbox,
  gate and canary builds stay generic). `auto`: the builder probes THIS machine (`tools/gamebuild/cpuprobe.h`: aarch64
  `getauxval(AT_HWCAP/AT_HWCAP2)`, the kernel's feature set that every core has, + the MIDR of every core; x86_64 cpuid +
  xgetbv -> x86-64-v2/v3/v4 level, vendor:family:model; v4 = AVX-512 F/BW/CD/DQ/VL AND the OS saves the ZMM
  state, XCR0 bits 1,2,5,6,7: v4 autodetected for game code only, library builds stay v2/v3) and maps the probe to compiler flags with `cpumap.tsv`; the flags
  REPLACE the profile's `-mcpu=` / `-march=` / `-mtune=` words. Tune goes through `-Xclang -tune-cpu -Xclang <cpu>`
  (zig cc reads `-mtune=X` as `-mcpu=X`). Generic is used for: an unknown core or CPU, a map without a `use` line for the
  arch, a build for another arch than the host's (`--target`), a compiler that is not the builder's zig. `--cpu auto` and
  `--cpu-level` are exclusive (exit 3, EX_INPUT). On a probed build the object cache key holds the full probe string.
- `cpumap.tsv` is DATA shipped in the builder folder next to `bin/` (`builder.sh` copies it; never fetched): `feat` lines
  (probe feature -> compiler feature), `core` lines (MIDR or vendor:family:model range -> clang CPU + rank), `use` lines
  (policy per arch: `features`, `tune`, `level`, and `maxlevel=vN`, which caps the x86 level: `maxlevel=v3` keeps v4
  opt-in). A map change is a lifter-channel change and needs the board A/B (G4 per
  board) before it lands.
- `<lib>.cpu` (next to `<lib>`, written before `<lib>.id`, the commit mark): line 1 `gamebuild-cpu 1`, then `mode
  generic|auto` (`auto` whenever `--cpu auto` was applied on this machine with the builder's zig, even when the pick came
  out generic, so a later map or CPU change reports 10; `generic` for `--cpu generic`, another `--target`, another compiler), `probe <probe string>`, `flags <flags or empty>`, `needs <comma list of probe features the code needs>`.
- `gamebuild --probe [--cpumap f]`: prints `probe`, `flags`, `needs`, `tune`, `why`, `map` lines; exit 0.
- `gamebuild --check-cpu <lib> [--cpumap f]`: exit 0 `ok` (generic build, or this CPU still maps to the flags it was built
  with); exit 10 `stale` (this CPU maps to other flags now: rebuild; running the library is safe); exit 11 `unsafe` (the
  library needs features this CPU lacks: never run it). Other exits are usage errors (3).
- Setup (sys-host, follow-up in the hos channel): the setup check runs `{builder}/bin/gamebuild --check-cpu {lib}` at
  start; 10 -> NEED_BUILD (rebuild, booting the old library is allowed), 11 -> NEED_BUILD and the game never boots that
  library. Ports opt in by adding `--cpu auto` to their setup argv once the map has `use` lines for that arch.

## r17. Port units in one app
Runtime calls and one mk output; no Cpu, hook or generated-code part.
- **Unit rows:** `void hle_impl_rows(const void *start, const void *stop)` (A64) and `hle32_impl_rows` (A32) give the
  dispatcher the selected port unit's own HLE rows (`HleImpl` / `Hle32Impl` arrays: the unit's section
  `hle_impls_<code>` / `hle32_impls_<code>`, made by compiling the unit's files with `-DNXGLUE_UNIT=<code>`, ELF only).
  The link-wide section bounds are weak (ELF): every row may sit in units' own sections.
  `hle_lookup_impl` / `hle32_lookup_impl` look there first, then in the link-wide section. Called once, before boot.
- **Module aliases at run time:** `gl_module_alias_set(const char *pairs)` (modalias.h), before dispatch_init;
  `GUESTLIFTER_ALIASES` as a compile define is gone (`#error` when given); mk output `GUESTLIFTER_ALIAS_PAIRS` holds the
  pairs. One runtime object now serves every unit of an app.

## r15. The cheap call path
GUESTLIFTER_ABI 2 is this Cpu layout (a field read by generated code). The Cpu32 (a32) layout does not have it.
- **Cpu.gate_flags** (`uint32_t` at 344, in the former pad; `sizeof(Cpu)` and `v` at 512 as before it;
  `_Static_assert`): the running thread's copy of `g_fnprof` (bit 0 profiling, bit 1 core-gate preemption). `FN_ENTER`,
  `FN_ENTER_L` and `LOOP_EDGE` read it (`GL_GATE(c)`, a relaxed load off `c`): no GOT access from the game code library.
  `g_fnprof` stays the one truth and the word core/rt sets (`NxrtConfig.preempt_word`); `fnprof_hit` reads it.
- **Who writes the copies** (rt/fnprof_impl.h, hooks.h): `rt_gate_publish()` copies the word into the current Cpu of
  every host thread that runs guest code (called after each change: core/rt through `NxrtCpuOps.preempt_changed`, core
  CONTRACTS r6; the fnprof window itself). `rt_gate_enter(c)` / `rt_gate_switch(c)`: c becomes this host thread's
  current Cpu and copies the word (the core/rt binder calls them in `ctx_run` and `ctx_inherit`); `rt_gate_thread_leave()`
  at thread end. A leaf spinlock guards the list; a switch holds it while it changes the current Cpu, so a publish never
  writes a Cpu that stopped being current. A port with its own kernel calls the same four functions.
- **Entry check only where it matters** (glgen, regs = lazy | strict): `FN_ENTER_L` is emitted in functions that call
  (`bl`, `blr`), jump out (`b`/`b.cond` out of the function, `br`, a jump table, falling off the end) or loop (a back
  edge). Leaves get none: they return soon and their caller checked. The back edges of a function that calls are
  `LOOP_EDGE()` (a loop around a call to a leaf keeps a preemption point per iteration); other back edges keep the plain
  barrier unless `preempt = loop_edge`. Profile `fnprof = on` (make `FNPROF=on`, glgen `--fnprof`, `<gen>/*/fnprof.txt`
  = `on`: hash it into GAMELIB_ID like preempt.txt) keeps today's form: every function has the check, back edges as
  preempt says. regs = mem keeps `FN_ENTER` in every function. A32 is unchanged (Cpu32 entries read `g_fnprof`).
- Dead tails (no ABI part): an instruction with no label after `b` / `br` / `ret` / a trap is not emitted (stat
  `dead_insns`), except in `all_labels` functions, patched instructions, and (lazy form) anything the entry flow reaches.
  Reachable traps keep their spills (`rt_fatal_trace` prints the guest registers). Stat `leaf_noentry` counts leaves.
- Ports: nothing to do for the default (`fnprof` off). The core/rt binders assert GUESTLIFTER_ABI 2.

## r16. On-device builds use the CPU to the full
The default of section r14; no generated-C part. Both lifted code and library code use the instructions the CPU has.
- `gamebuild` without `--cpu` = `--cpu auto`. With `--cpu-level` and no `--cpu` = generic + that level
  (as before). `--cpu generic` keeps the profile's flags. Every port whose setup runs `{builder}/bin/gamebuild` (the core
  binder's argv, a port's own code phase argv) gets the probed build with no argv change. Buildbox, gate and canary
  builds do not run gamebuild (ports compile their game code with make), so they stay generic.
- The shipped `cpumap.tsv` has `use aarch64 features tune` and `use x86_64 level tune` (no `maxlevel`: x86-64-v4 on
  machines with AVX-512 + OS ZMM state).
- Support floor ("the launcher / generator should fail with error if attempted on arm8.0 or older machine,
  and also x86 v2 or older"; no fallback): `tools/gamebuild/cpuprobe.h` (CP_FLOOR_X86 / CP_FLOOR_A64, `cp_floor_met()`, one message "this CPU is below the nxglue floor (<floor>): missing <list>") is the one table (aarch64 = ARMv8.2 + lse crc
  rdm rcpc dotprod fullfp16, probe names atomics crc32 asimdrdm lrcpc asimddp fphp asimdhp; x86_64 =
  x86-64-v3: the v2 set + avx avx2 bmi1 bmi2 f16c fma lzcnt movbe; aes/sha2 are not floor);
  the library launcher includes the same header. Any build for this machine's arch (whatever `--cpu` / `--cpu-level`
  say) on a CPU below it exits 8 (`fail cpu`, the message names the floor and the missing features) before any work
  folder or compile; a build for another arch is not judged. `--probe` prints `floor ok <name>` or
  `floor below <name> missing <list>`.
- x86-64-v4 picks add `-mprefer-vector-width=256` (cpumap.tsv `levelflags x86_64 v4 ...`, a new line kind: extra flags for
  one x86 level), as the library v4 build.
- Guest crypto/CRC (AESE/AESD/AESMC/AESIMC, SHA1*, SHA256*, CRC32*) are portable C in simd.h / a32/crypto32.h (tables,
  no intrinsics), so a probe without aes/sha2 runs the same helpers; tests/test_crypto_flags.sh checks feature-off vs
  feature-on builds give the same bytes.
- `lrcpc` is not mapped (no `+rcpc`): cpu.h's guest LDAR / LDAXR are `__ATOMIC_ACQUIRE` loads, which +rcpc compiles to
  LDAPR (RCpc), weaker than the guest's RCsc LDAR (a guest STLR then LDAR to another address could be reordered).
- FP results: the flags cannot change contraction. zig cc compiles C with `-ffp-contract=on` (one expression fuses, two
  statements do not) whatever the target; AArch64 always has FMA (features and tune do not change which `fmuladd` fuse);
  x86 v3 and v4 both have FMA (v4 = v3's fusion). Only a v2 machine fuses less (no FMA), and a v2 machine could not run
  the v3 build before.

## r18. hle_keep: the port's kept bodies as a profile key
A profile key (PROFILE_REV 10), default empty: without it no argument, generated C or kit changes.
- **Key** `hle_keep = <path>` (same path forms as `hle`, incl. `lib:`): a list in the `hle` format (one mangled name per line,
  `#` comments) of names of the `hle` list whose lifted body is kept as `hle_<symbol>__lifted` (r9 `--hle-keep`). Refused
  without `hle`, and with `arch = a32` (not an a32 key).
- **glgen**: `--hle-keep FILE` may be given more than once; the lists are joined (a port list and an sdkbind dual-build list
  together). Before, the last one won.
- **mk/guestlifter.mk**: `GL_HLE_KEEP`; `make gen` passes `--hle-keep <list>` after `--hle` for each `hle_modules` module
  (fails when the file is missing). The port's Makefile adds no `GL_GENARGS` word for it.
- **mk/gamebuild.mk / tools/gamebuild**: the gamebuild profile key `hle_keep` (path relative to the profile, like `hle`); the kit
  copies the list into gamebuild-src/ (refused when its file name equals the hle list's) and gamebuild passes `--hle-keep`
  beside `--hle`. A missing list fails as input. The kit path check also covers `genargs` (no absolute path of the build
  machine; a player build cannot open one).
- The port skeleton (core/port CONTRACTS 2.3) turns the same list into the entry's `NXRT_HOOK_KEEP` slots.
- Tests: test_profile_cpp (3 cases), test_glgen hlekeep (twice = joined), test_gamebuild (hle_keep args, missing list).

## r19 (2026-12-06, build gap sdkbind-mk; prop/build/sdkbind-mk)
Additive, tooling only: GUESTLIFTER_ABI unchanged, no generated-C change for any profile (without `sdk_bind`, or `off`, the include adds no rule).
- `mk/sdkbind.mk` (the bundle's shim of `tools/guest-lifter/mk/sdkbind.mk`): a port that states `sdk_bind` / `sdk_bind_deny` in
  guestlifter.profile adds `include $(NXGLUE_SDK)/mk/sdkbind.mk` after mk/nxglue.mk and `GEN_OBJ += $(GUESTLIFTER_SDKBIND_OBJ)`.
  `guestlifter-gen` then depends on `$(B)/sdkbind.local/thunks.c`, made by the bundle's `sdkbind` (`$(NXGLUE_SDKBIND)`) from
  the profile and its exefs folder; guestlifter.mk feeds `hle-<module>.txt` to the generator (r9). `GUESTLIFTER_SDKBIND_KEEP=1` = dual build (`--keep`).
- `GUESTLIFTER_SDKBIND_OBJ` = `$(B)/obj/sdkbind/thunks.o`: the plan (`nxglue_sdk_plan`, core/rt CONTRACTS 9) + thunks, compiled with
  `GUESTLIFTER_SDKBIND_CFLAGS` (default: the port's GENFLAGS) and `-MMD -MP`. Empty when sdk_bind is off. No environment variable.
- Tests: tools/sdkbind/tests/test_mk.sh (`make -C tools/sdkbind test`): the include against the real tool and sys-host's real rows.

## r20. Guest setjmp / longjmp in lifted A64 code (prop/guest-lifter/a64-setjmp, 2026-12-11)
Additive: GUESTLIFTER_ABI unchanged (no Cpu field, no hook signature changes; one new runtime function generated code
calls, as rt_cold_miss in r9). Generated C changes only in functions that call a function named setjmp (minor).
- **glgen** (gen.cpp baseline form, reglocal.cpp locals form): a direct call (BL, in the module's text) to a function whose
  guest name is `setjmp`, `_setjmp`, `__setjmp`, `sigsetjmp`, `__sigsetjmp` or a PLT veneer of one (`plt_` names) is
  followed, before the usual reloads, by `GL_SJ_SET(rt_sj_begin(c, <return address>, <guest sp>, __builtin_frame_address(0)))`:
  a site record and a host setjmp in the caller's own frame. The locals form first copies the callee-saved register
  locals the guest's setjmp keeps (x19-x29, sp, v8-v15 that the function has) into volatile arrays of that frame (declared at
  function scope, one pair per site: a block-scope array's stack slot may be reused before the longjmp comes back) and
  takes them back when the host setjmp returns a second time; x0 (the longjmp value) and the rest come from the Cpu
  struct as after any call. The Cpu-struct form has nothing to take back (the guest's longjmp restores the Cpu struct).
  `--cold-split` keeps a function with a setjmp site whole (a piece's tail call would replace the frame). The stats line
  counts `setjmp_sites`. Calls through a register (BLR) or out of the text get no record (their longjmp still stops).
- **Runtime** (`rt/sjlj_impl.h`, A64 builds; the A32 layer keeps `rt/a32/sjlj32_impl.h`): `gl_sj_buf *rt_sj_begin(Cpu *,
  uint64_t ret, uint64_t gsp, const void *hframe)` keeps up to 32 records per host thread (TLS), keyed by {Cpu, return
  address, guest sp}; a new one frees the same Cpu's records whose host frame is below it (returned frames) and any
  record of the same return address and guest sp (that guest frame, called before at another host depth, has returned).
  `rt_sj_catch(Cpu *)` is called by the dispatcher's miss path (no function at c->pc, before the FATAL): a record with
  c->pc, c->sp and a host frame above the dispatcher's (the innermost such) takes a host longjmp into its setjmp caller. The guest's setjmp and
  longjmp stay lifted as they are (the longjmp's BR x30 is what reaches the miss path). cpu.h: `gl_sj_buf`, `GL_SJ_SET`,
  `GL_SJ_JUMP` (sigsetjmp / siglongjmp without the signal mask; setjmp / longjmp on _WIN32).
- Limits: host frames between the longjmp and its setjmp caller are skipped (only lifted code may be there: an HLE
  function that calls back into guest code and is longjmp'd over does not run its tail); a guest longjmp that ends in RET
  (not BR x30) returns to its own caller as before.
- Tests: difftest fixture `d11_sjlj` (setjmp through a veneer and directly, a longjmp two lifted frames down, one call
  through a register, two live sites in one frame, one site called at one guest sp from two host depths) against the real CPU on every lifted arm; self-test arm
  `x86-BROKEN-sj-snap` (locals restored from the wrong snapshot slot) must be caught; d11 is an LR reader (R1 plant).

## r21. One runtime for A64 and A32 units (owner 12-13 "yes fix that 32/64 coexistence"; prop/guest-lifter/one-binary)
Major: GUESTLIFTER_ABI 3 (hooks changed; the Cpu and Cpu32 layouts are unchanged; generated C is unchanged for every
profile, A64 and A32: it calls the same runtime names). Owner-approved ABI step (12-08 question 2 named it, 12-13 go).
- Why: an app links all its port units into one executable, and one lifter runtime object serves them all. Until r21 the
  implementing file was compiled per guest kind (with `GUESTLIFTER_A32` it held the A64 dispatcher's 37 globals, built for
  the A32 layout, plus the A32 layer), so an A64 and an A32 runtime defined the same global names (`dispatch_init`,
  `hle_register`, `hle_slot_name`, `rt_fatal_trace`, `g_fnprof`, ...) and the app had a second executable for A32 units.
- **The implementing file is guest-kind neutral**: it always holds the A64 runtime (dispatch, sjlj, sampler, fnprof) and the
  A32 layer (rt/a32: dispatch32, sjlj32, divide32, svc32, fnprof32), compiled with `GUESTLIFTER_RT_CFLAGS` (now the same for
  every guest kind: `-I include/guestlifter -I include/guestlifter/a32 -I include/guestlifter/rt/a32`). It refuses
  `GUESTLIFTER_A32` (#error); an A32 unit's own code gets `GUESTLIFTER_A32_CFLAGS` (`-DGUESTLIFTER_A32=1`), never the
  implementing file. mk/guestlifter.mk sets both; a port skeleton filters the A32 flags out of the implementing file's
  object. One process runs one guest kind (the selected unit's); the A64 layer stays idle in an A32 game and the reverse.
- **Names**: the A32 layer's HLE slot name lookup is `hle32_slot_name` (hle_slot_name is the A64 one); its HLE heap is
  `hle32_alloc` over `HLE32_HEAP` (hle_alloc keeps the A64 layout's heap); its game code tables are `GameLibTables32` /
  `GameLibModule32` from `gamelib32_tables()` (core/rt compat gamelib.h; the A64 names are unchanged); its layout numbers
  are `GUEST32_LO/HI`, `HLE32_BASE/SIZE`, `HLE32_HEAP/HEAP_SIZE` (core/rt compat rt.h, the NXRT_LAYOUT_A32 preset, next to
  the A64 `GUEST_LO` ... names; in an A32 unit's code `GUEST_LO` ... are the A32 numbers, as before).
- **Which kind runs**: the runtime notes an A32 game at its first `hle32_register` (the loader binds the imports first) or
  `dispatch32_init` (static `gl_rt32_active`); `rt_fatal_trace` then prints the A32 register file, `hle32_slot_name` and
  the r11 chain, else the A64 view. `fnprof_hit` calls the A32 entry watches (`fnprof32_hit`) only in an A32 game and only
  with profiling bit 0 set (the watches set it): the A64 preemption path (bit 1) is unchanged.
- **Hooks**: `kernel_current_cpu32` (the A32 binder's) is referenced weakly: an app with no A32 unit has none, and the A32
  layer never runs there. The core/rt A32 binder's context starts with its `Cpu` view (`NxrtGl32Ctx {Cpu a64; Cpu32 a32}`),
  so its weak `kernel_current_cpu` is the A64 binder's function (the link keeps one weak copy); its allocator hook is
  `nxrt_guestlifter32_hle_alloc` (hle32_alloc). The weak names both binders define are pinned by core/port `mix-check`.
- Tests: core/port `skeleton-check` (the implementing file neutral, refused with GUESTLIFTER_A32), `mix-check` (the neutral
  runtime + an A64 and an A32 unit's instantiation linked into one object: no duplicate strong symbol; the shared weak
  names), `t_port_units t_window` (the A64 units' window and an A32 unit's low 4 GB reserved as two ranges); core/rt
  `binders-check` (the implementation neutral, refused with GUESTLIFTER_A32); tests/a32rt with the neutral flags;
  `make contract-check PORT=<A64 or A32 port>` (contract-check32 is gone: one implementing file for every kind).
- Ports: nothing to do (the skeleton builds the implementing file; a port's own runtime/guestlifter_rt.c, none today, must
  be built without GUESTLIFTER_A32).
