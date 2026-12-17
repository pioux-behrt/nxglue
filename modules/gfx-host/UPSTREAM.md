# Upstream: where the code comes from

## LASRecomp (MIT, peiikai/LASRecomp)

- **Base (since 2026-11-08, M1a S1): LAS Recomp `beta_6` at `514f7281329dc52a3f6b42b947030571038806c3` (2026-11-08, "Merge
  pull request #638 from peiikai/android-touch") with PR #633 merged** (branch `panvk-varying-compact` at `a39385b`,
  our LASRecomp fork). That merge is LAS Recomp `c7539a7298da0e899fd8e58d95d588d6ee16da98`, branch `m1a-gfxhost` (a local
  branch, not published; the rule: upstream + merged PRs, not our unmerged branches).
- Plus these commits from our fork (our LASRecomp fork, branches `gmem-ssbo` and `structured-shaders`), cherry-picked in this order onto the previous base (local LAS Recomp branch `nvnvk-base`; none is in beta_6):

  - 2d5cef3 translate: vertex/fragment storage-slot loads as their own buffers
  - 66c46da vulkan: bind storage slots' ranges for GS<k>, default on with the copies' table
  - 590755a tools: test_translate_corpus, the translator over the game's own shaders (not carried here)
  - 6f4edf6 translate: don't structure a program that has a BRX
  - 67b4e53 maxwell: move texture fetches down to their first use (NXGLUE_DEBUG_FEATURE=sink_tex=1 here)
  - 44149d8 maxwell: read constant buffers 16 bytes at a time at register offsets (NXGLUE_DEBUG_FEATURE=cb_vec4=1 here)

  Every merged upstream fix of ours (#527–#579) is already in beta_6. CB_VEC4 and SINK_TEX are off by default (opt-in switches), as in the fork.

- Copied from LAS Recomp `runtime/nvn/`: core into `src/nvn/` (LAS Recomp's own features stay LAS Recomp's: its `runtime/grezzo-la/`
  plugin); `tools/test_spirv_varyings*` (PR #633); `third_party/smaa`, `third_party/imgui`. LAS Recomp's runtime headers
  were kept verbatim in `compat/la/` until 2026-11-10; what the core used of them (the log line writer, the cache
  maintenance helper, the option values) is now the library's own (`src/nvn/host.h`, `include/gfxhost_stage_a.h`).
- Not copied: LAS Recomp's Metal backend (`metal.m`, `renderer.m`). Apple goes through MoltenVK later.
- LAS Recomp's Android code (from mamcjr's LASRecompAndroid and LASRecomp-Android-Plus, both MIT) was taken verbatim under its
  `#ifdef __ANDROID__` / `PLAT_TOUCH`, including `src/nvn/vulkan/android_driver.c`, and removed on 2026-11-10 (it
  was never built or tested here). Porting a new LAS Recomp beta skips Android-only changes.

### History of the base

| Date | LAS Recomp base | Range ported | gfx-host commits |
|---|---|---|---|
| 2026-11-05 (M0) | `beta_6` `6f76ef8` + the 6 fork commits | (the first copy) | `530a4d9` |
| 2026-11-08 (M1a S1) | `beta_6` `514f728` + PR #633 = `c7539a7` | `6f76ef8..c7539a7` of `runtime/nvn/` and `runtime/*.h`: 27 LAS Recomp commits (23 of beta_6 + 4 of #633), the Metal-only ones skipped | branch `la-beta6-sync`, `5424fe1..` (one commit per LAS Recomp commit or group, each naming it) |

The 2026-11-08 port, by LAS Recomp commit:

| LAS Recomp commits | Here |
|---|---|
| 99831c7, fbbd98d, 84dbb44, 21b50c0, 91c0200, ab1e273 + 17b55ef, 057afe2, 60645c8, 3356929, 856103b, 164b5b5 | one commit each, the core part; new knobs through `gfxhost__getenv`; LAS Recomp's driver-id tests as `src/device/` facts |
| 3ee4400, e781b0b, 2745a5e, 5fcc9f2, 4a3c01f, 202916d, ee37681, 0c3fced (Android) | one commit, verbatim under `__ANDROID__` (volk's device load in `src/device/vk_setup.c`); removed 2026-11-10 |
| 6623cee, 5619d13, a5c2932, a39385b (PR #633) | already here as V1: one implementation kept, LAS Recomp's knob name accepted |
| c3907ee, 1a3f591 and the Metal halves of 91c0200, ab1e273, 99831c7 | not applicable (Metal) |
| f8993eb, the `weather.c` line of 60645c8 | LAS Recomp feature files: LAS Recomp's own tree (not here) |
| the 5 drifted `runtime/*.h` (`settings.h`, `rt.h`, `platform.h`, `kernel.h`, `input_bind.h`) | then the verbatim copies; gone since 2026-11-10 |

## Porting a new LAS Recomp beta

Diff LAS Recomp `runtime/nvn/` between the base above and the new beta, apply it here (same file layout), and record the new
base and the range in this file. What the 2026-11-08 port did, as a recipe:
- a 3-way merge per LAS Recomp commit (`git merge-file`, base = the previous LAS Recomp base's file, theirs = the commit's), in commit
  order, skipping Metal files and LAS Recomp feature files (they stay in LAS Recomp's tree);
- every new `getenv` becomes `gfxhost__getenv` (`grep -n 'getenv(' src/nvn | grep -v gfxhost__getenv` stays empty);
  a new translator global also gets its `src/api/xlat_shim.h` name (`make nm-check`, `make symcheck`);
- a vendor / driver id test becomes a fact in `src/device/`; LAS Recomp's `create_device` additions go
  to `src/device/vk_setup.c` or `adopt_device`;
- a new `g_settings` read by the core becomes a host option (`GFXHOST_OPT_*`, la_host.c);
- the core includes no LAS Recomp header: a helper a new LAS Recomp commit takes from LAS Recomp's `runtime/*.h` becomes the library's own
  (`src/nvn/host.h`), and a new LAS Recomp value read by the core a named constant (`include/gfxhost_stage_a.h`);
- `make coupling-core`: stays at libc only (a new LAS Recomp symbol is a bug); `make nvn-signatures` if cmdbuf.c lines
  moved;
