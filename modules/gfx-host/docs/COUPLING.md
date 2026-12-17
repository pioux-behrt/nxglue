# Coupling to LAS Recomp's runtime: none left

The code under `src/` came from LAS Recomp's NVN runtime (`runtime/nvn/`, `UPSTREAM.md`). Milestone M1 moved it off
LAS Recomp's runtime step by step; since 2026-11-10 nothing is left:

- **Link level.** `make coupling-core` lists what `libgfxhost.a` needs that it doesn't define, minus libc, Vulkan,
  the C++ runtime and shaderc: `dladdr` and `mprotect` (libc). The core calls no LAS Recomp function and reads no LAS Recomp
  global; every service from the port goes through the host table (`include/gfxhost.h` `GfxhostHost`, stage A) or
  the 1.0 API (`include/gfxhost_next.h`). (LAS Recomp's game features were LAS Recomp's plugin, the stage-A plugin layer; it went in v0.3.0, CONTRACTS r69.)
- **Header level.** No file includes a LAS Recomp header. The library's verbatim copies of LAS Recomp's runtime headers and the
  layout asserts made from them were removed on 2026-11-10. What the core used of them is the
  library's own: the log line writer and the data cache maintenance helper (`src/nvn/host.h`, from LAS Recomp's `rt_log`
  and `plat_cache_op`, MIT) and the values of the resolution, upscaler and anti-aliasing options
  (`GFXHOST_RES_*` / `GFXHOST_UPSCALE_FSR1` / `GFXHOST_AA_SMAA` in `include/gfxhost_entry.h`, LAS Recomp's numbers).
- **Build.** The Makefile names no LAS Recomp path. A port's shader variant seed is `SHADER_SEED=<file>` (optional).
- **Settings.** The core reads `GFXHOST_*` names through the host; a port's own prefix is the port's
  (`gfxhost_util_settings_from_env_spec`, `docs/CONTRACTS.md` §1.14). At the start of M1 the core read 171 distinct
  LAS-lineage `<P>_*` variables.

**Regression baseline.** The extraction was checked against the M0 copy, commit `530a4d9` (two games' shader corpora
translated byte-identical); `docs/CONTRACTS.md` names it.

The work list this file used to hold (the stage A / B / C tables of M1) is in the repository history.
