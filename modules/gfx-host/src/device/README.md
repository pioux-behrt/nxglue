# Device policy: the evidence behind the rows

The device-policy table is `g_knobs` in `policy.c` (CONTRACTS §1.2 "Device-policy rows"). Each row's
class values and floor are measured, and this file records the evidence next to the table. It
also keeps the checklist of version-gated rows (rule 5). Rows added before this file existed cite their
evidence in their commit messages and in the captures in `tests/profiles`.

## `NXGLUE_DEBUG_FEATURE=varying_compact`: varying renumbering

**Row.** Core default `0`. The DESKTOP, PANVK, TURNIP and SOFTWARE classes are `1`. Floor: a Mesa driver
(`gfxhost__dev_is_mesa`: `driverInfo` starts with "Mesa ", or a Mesa `VkDriverId`), else `0`. So the row is on for
every Mesa driver and off for libmali, Qualcomm's driver, MoltenVK, and NVIDIA's, AMD's and Intel's Windows drivers
in the desktop class. It has no version check (rule 2: applying the fix everywhere was measured free).
The setting overrides it either way. Create logs the value with its reason.

**The bug it works around.** On Valhall (Mali v9 / v10: G57, G610, G710), PanVK before Mesa 26.1 compiles a
fragment shader that has 16 or fewer input slots to read its varyings with `LD_VAR_BUF_IMM`. That instruction's byte
offset is 16 × Location, held in an 8-bit field. An input at Location 16 or above overflows the field, and the shader
reads garbage: white triangles over most of the scene.
- **Fixed by** Mesa `0f0a3225a599` (MR !38681, "panvk: Pass the varying layout from the VS to the FS compile"),
  first in 26.1.0. No 26.0.x release has it.
- **Distributions above the support floor (25.3) that have the bug:** Fedora 43 (25.3) and Ubuntu 26.04 LTS (26.0).
- **How it was found:** LASRecomp's Field shaders use varying Locations 24-27. The bug was found by bisecting Mesa
  on the Rock 5B (RK3588, Mali-G610, panthor). The translator gives varying *k* Location *k* on both sides, as LAS Recomp's
  does, so any game that uses a varying at 16 or above hits it.

**Evidence for "on for every Mesa driver"** (LASRecomp PR #633, the same pass; owner, 2026-11-08):

| Driver | Result with the renumbering on |
|---|---|
| PanVK 25.3.6, 26.0.3 (Rock 5B) | clean images, no errors; without it, white triangles |
| PanVK 26.1.6, 26.2.4 (Rock 5B) | clean, no errors (fixed drivers, renumbered anyway) |
| Turnip (Dragon Q6A) | clean when forced on; no GPU-time cost (2026-11-07 benches) |
| RADV 25.2.8 (x86_64 build host) | no cost: 11.36 vs 11.38 ms |
| ANV | clean |
| NVIDIA (proprietary) | off: not a Mesa driver |
| NVK | untested |

**Probe.** A `varying_offsets` startup probe (a prototype, not in this repository) detects the bug. It fails
on the Rock 5B's PanVK 25.3.6 ICD, where all 15 Locations from 16 to 30 read wrong (varying mask `0x7fff`). It passes,
with mask `0`, on PanVK 26.2.4 (two RK3588 boards), lavapipe 25.2.8, RADV 25.2.8, libmali g29p1 and Turnip 26.1.3. The
plan (2026-11-08) is to narrow the row to drivers where the probe fails, once the
startup probes run at create. Until then, the every-Mesa-driver default above stands.

**Tests.**
- `make test-varyings` runs `tools/test_spirv_varyings.py` (synthetic pairs) and `tools/test_spirv_varyings_render.py`
  on lavapipe. The render test covers VS → FS, VS → GS → FS, VS → TCS → TES → FS and VS → TCS → TES → GS → FS, with the
  renumbering off and on. The images are compared word for word, and each renumbered pair goes through `spirv-val`.
- `tests/b2lib/t_lib_varyings.c` checks the row, the Mesa test on real `driverInfo` strings, the create line, the
  value the C0 bridge hands the core, the usage manifest row, and a pair from the library's translator.
- `tests/b2/t_settings.c` (`t_setting_policy_rows_per_class`) checks the row for every forced class on lavapipe.

## `NXGLUE_DEBUG_FEATURE=gather_nudge`: gather coordinates + half a subtexel

**Row.** Core default `0`; TURNIP `1`. No feature floor. When on, the stage-A core and the B2 translator use the
device's `subTexelPrecisionBits` (8 on every captured device: 1/512 texel). The setting overrides it either way.

**What it does.** Every gather (TLD4, TLD4S, with or without a depth compare) on a 2D texture or 2D array moves each
coordinate by 1 / (level-0 size × 2^(bits + 1)) before `textureGather`. The layer, the depth reference and cube
gathers are left alone. The bias is Ryujinx's `InsertCoordGatherBias` (Ryujinx.Graphics.Shader
Translation/Transforms/TexturePass.cs, MIT). Ryujinx turns it on for AMD's and Intel's Windows drivers; the Ryujinx Neo
fork (MIT, its Turnip gather-bias note) also turns it on for Turnip, where it fixes 64-pixel dark squares in
one game's sun shadows. Maxwell rounds a gather coordinate to 1/256 texel before it picks the 2x2
footprint; hardware that doesn't picks the footprint one texel lower for a coordinate a hair below a texel centre.

**Evidence** (a boundary test, 2026-11-11: a 16x16 R32F texture, a compute shader gathers at 8.5 + d texels in x and
in y, steps of 2^-14 and 2^-20 texel; the d at which the footprint's low texel moves from 7 to 8):

| Driver (device) | without the bias | with +1/512 texel |
|---|---|---|
| Maxwell (per Ryujinx Neo's measurements) | -1/512 | - |
| RADV 25.2.8 (Radeon 780M) | -1/512 | -2/512 (one subtexel early) |
| libmali g29p1 (Mali-G610, Rock 5B) | -1/512 | -2/512 |
| PanVK 26.2.4 (Mali-G610, Rock 5B) | -1/512 | -2/512 |
| Turnip 26.1.3 (Adreno 643, Dragon Q6A) | 0 | -1/512 (Maxwell's) |
| lavapipe 25.2.8 | 0 | -1/512 |

So the bias is right on Turnip and wrong on RADV and Mali, which round as Maxwell already. lavapipe also lacks the
rounding; the SOFTWARE class sets no row (lavapipe is the CI device, not a target). Qualcomm's own driver is not
measured, so QCOM sets no row either.

**Tests.** `tests/core/t_core_xlat.c` (`t_gather_nudge_*`: off, 2D, other bit counts, arrays, cube, plain
lookups); `tests/b2/t_settings.c` (`t_setting_policy_rows_per_class`).

## Version-gated rows (rule 5)

These are ordered by the Mesa or driver version that lets each row go. Raising the support floor past a version
means deleting the rows above it.

None yet. `NXGLUE_DEBUG_FEATURE=varying_compact` is not version-gated: it applies to every Mesa driver. Once the support floor
reaches Mesa 26.1, the bug it works around is gone everywhere, and whether to keep the row is an open question.
