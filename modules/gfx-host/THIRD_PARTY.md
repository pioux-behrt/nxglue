# Third-party code and references

## Code this project comes from

- **LAS Recomp** (<https://github.com/peiikai/LASRecomp>), MIT, Copyright (c) 2026 Peiikai. The NVN core in `src/nvn/` (nvn.h, objects.c, Maxwell translator, Vulkan back end, shader preparation) derives from LAS Recomp, and
  `tools/test_spirv_varyings*` comes from its `runtime/nvn/` and `tools/` (two small helpers in
  `src/nvn/host.h` from its `runtime/` headers). Licence: `LICENSE.LASRecomp`. `UPSTREAM.md` lists the LAS Recomp base and every
  commit ported since; files taken from LAS Recomp say so in their first lines.
- **LASRecompAndroid** (<https://github.com/mamcjr/LASRecompAndroid>), MIT, Copyright (c) 2026 Peiikai and
  Copyright (c) 2026 mamcjr and LASRecompAndroid contributors. LAS Recomp's Android code, which came from it, was
  carried verbatim under `#ifdef __ANDROID__` in earlier history and is not in the current tree. What is still here
  from it: the translator's fast min / max option (`NXGLUE_DEBUG_FEATURE=fast_minmax`, on for Turnip, off elsewhere). Licence:
  `third_party/LASRecompAndroid-LICENSE.txt`. `UPSTREAM.md` also names
  LASRecomp-Android-Plus (MIT) as a source of LAS Recomp's Android code; its author is not recorded here.
- **UprisingRecompiled / zakuro** (<https://github.com/Angle-Brackets/UprisingRecompiled>), MIT, Copyright (c) 2026
  fearkov (the zakuro runtime, `zakuro/LICENSE`). The PICA200 front end in `src/pica/` (command processor, GX engines,
  texture formats, vertex input; the shader decode, reference interpreter and GLSL translation; the Vulkan raster's
  surfaces, pipelines, fragment uniforms and lookup tables) is designed after its `zakuro-gpu` crate (lib.rs,
  registers.rs, format.rs, texture.rs, shader/isa.rs, shader/mod.rs, shader/glsl.rs, raster.rs vertex input,
  raster/hardware.rs, lighting.rs, proctex.rs, fog.rs, blend.rs, shaders/shade.vert's vertex placement; the screens'
  panel read after zakuro-core lib.rs) and
  re-implemented in C; its fragment shader `shaders/raster.frag` is carried as GLSL source in
  `src/pica/shaders/raster.frag` (its text, our input block marked `gfx-host:`; compiled at run time, never its SPIR-V
  blobs). No Rust and no generated data is carried. Licence: `LICENSES/zakuro-gpu-MIT.txt` (repo root).
- **Ryujinx** (MIT, Copyright (c) Ryujinx Team and Contributors). The shader translator's structured control flow
  and parts of its instruction decoding come, through LAS Recomp, from Ryujinx's `Ryujinx.Graphics.Shader`; the
  translator's storage-buffer tracking follows the idea of its GlobalToStorage pass. Licence:
  `third_party/ryujinx-LICENSE.txt`.
- **AMD FidelityFX Super Resolution 1** (<https://github.com/GPUOpen-Effects/FidelityFX-FSR>), MIT, Copyright (c)
  2021 Advanced Micro Devices, Inc. GLSL ports of EASU and RCAS in `src/nvn/vulkan/shaders.c` (through LAS Recomp).
  Licence: `third_party/fsr1-LICENSE.txt`.
- **Arm Accuracy Super Resolution (Arm ASR)** (<https://github.com/arm/accuracy-super-resolution-generic-library>,
  commit 0501f490, the generic library of <https://github.com/arm/accuracy-super-resolution>), MIT, Copyright (c) 2023
  Advanced Micro Devices, Inc. and Copyright (c) 2024-2025 Arm Limited (a mobile-tuned FidelityFX Super Resolution 2
  derivative). Vendored in `third_party/arm-asr/` with three local patches (memory types on UMA devices; barrier stages and storage-to-storage barriers; an optional all-GENERAL layout mode, off by default; see PROVENANCE) (subset, upstream commit and what was left out:
  `third_party/arm-asr/PROVENANCE`): its C++ core and Vulkan backend, with its prebuilt SPIR-V shader headers (no shader
  compiler at build time). The temporal upscaler behind `src/nvn/vulkan/upscaler.h` (CONTRACTS 1.38). Licence:
  `third_party/arm-asr/LICENSES/MIT.txt` verbatim, copied as `third_party/arm-asr-LICENSE.txt` and, as it travels with
  binaries, `LICENSES/Arm-ASR-MIT.txt` at the repository top.
- **AMD FidelityFX SDK v1.1.4 (FSR 3.1.4 upscaler)** (<https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK>, tag v1.1.4,
  commit c6efa6bf), MIT, Copyright (c) 2023-2025 Advanced Micro Devices, Inc. Vendored in `third_party/fidelityfx-fsr3/`: the
  upscaler component, its Vulkan backend, the shared host code and the GLSL of its ten passes (subset and one marked patch:
  PROVENANCE). The third temporal upscaler backend (`upscaler_fsr3.cpp`, CONTRACTS 1.38). Its SPIR-V is in generated headers
  (`third_party/fidelityfx-fsr3/gfxhost/permutations/`, our offline tool `tools/ffxperm`). Licence: `third_party/fidelityfx-fsr3/LICENSE.txt`
  verbatim, copied as `third_party/fidelityfx-fsr3-LICENSE.txt` and `LICENSES/AMD-FidelityFX-SDK-MIT.txt` at the repository top.
- **glslang** (KhronosGroup, through shaderc in nxglue-deps), BSD-3-Clause and other permissive licences: compiles the FSR 3.1
  GLSL inside the offline tool `tools/ffxperm` only (not linked into the library by it). Text: `LICENSES/glslang-LICENSE.txt`.
- **SPIRV-Reflect** (KhronosGroup), Apache-2.0, as the FidelityFX SDK v1.1.4 ships it: vendored in `tools/ffxperm/SPIRV-Reflect/`
  (PROVENANCE), used only by `tools/ffxperm`. Text: `LICENSES/SPIRV-Reflect-Apache-2.0.txt`.
- **Snapdragon Game Super Resolution 2 (SGSR2)** (<https://github.com/quic/snapdragon-gsr>, commit d926f074, the same tree as
  <https://github.com/SnapdragonGameStudios/snapdragon-gsr>), BSD-3-Clause, Copyright (c) 2023-2024 Qualcomm Innovation Center,
  Inc. Vendored in `third_party/sgsr2/`: the 2-pass fragment variant's GLSL (glsl_2_pass_fs, unmodified, reference) and
  `gfxhost/` copies of its two shaders with a small patch (push constants, bindings, gfx-host's motion vectors, reversed depth,
  a second output; PROVENANCE), compiled at run time by the library's GLSL compiler. The second temporal upscaler backend
  behind `src/nvn/vulkan/upscaler.h` (`upscaler_sgsr2.c`, CONTRACTS 1.38). Licence: `third_party/sgsr2/LICENSE` verbatim,
  copied as `third_party/sgsr2-LICENSE.txt` and, as it travels with binaries, `LICENSES/Snapdragon-GSR-BSD-3-Clause.txt`
  at the repository top. The Qualcomm and Snapdragon names say only where the code comes from (its clause 3).

- **Intel XeGTAO** (<https://github.com/GameTechDev/XeGTAO>, commit a5b1686c), MIT, Copyright (C) 2016-2021 Intel Corporation.
  In `third_party/xegtao/`: `gfxhost/xegtao_ao.frag`, our GLSL fragment-pass port of its main pass (GTAO horizon search,
  normals from depth, its default constants) with our own blur and apply passes (PROVENANCE lists what changed), compiled
  at run time by the library's GLSL compiler. The generic ambient occlusion of the pass-rule action `ao` (`exec_ao.c`).
  Licence: `third_party/xegtao/LICENSE` verbatim, copied as `third_party/xegtao-LICENSE.txt` and, as it travels with
  binaries, `LICENSES/Intel-XeGTAO-MIT.txt` at the repository top.
- **Snapdragon Game Super Resolution 1 (GSR 1)** (<https://github.com/SnapdragonGameStudios/snapdragon-gsr>, commit d926f074,
  the same commit as SGSR2 above), BSD-3-Clause, Copyright (c) 2023-2025 Qualcomm Innovation Center, Inc. Vendored in
  `third_party/gsr1/`: the mobile one-pass shader (`glsl/sgsr1_shader_mobile.frag`, unmodified, reference) and `gfxhost/gsr1.frag`,
  a copy with a small marked patch (push constants, binding 0, the texture coordinate from the fragment position; PROVENANCE),
  compiled at run time. The Upscaler row's `gsr1` value and the input upscale's `gsr1` upscaler (`NXGLUE_DEBUG_TEST=upin_upscaler`,
  `src/nvn/vulkan/exec_present.c`). Licence: `third_party/gsr1/LICENSE` verbatim, copied as `third_party/gsr1-LICENSE.txt`;
  byte-identical to `LICENSES/Snapdragon-GSR-BSD-3-Clause.txt` at the repository top. The Qualcomm and Snapdragon names say
  only where the code comes from (its clause 3).
- **Deband** (<https://github.com/crosire/reshade-shaders>, branch slim, commit fd002217, `Shaders/Deband.fx` 3.1), MIT,
  Copyright (c) 2015 Niklas Haas (the deband shader by haasn, from mpv's deband-pre.glsl), modified and optimized for ReShade by
  JPulowski. Ported in `third_party/deband/gfxhost/deband.frag`, a marked GLSL port of that file
  (PROVENANCE: commit, checksum, changes). `NXGLUE_DITHER=deband`. Licence: the file's header, verbatim as `third_party/deband/LICENSE`, copied as
  `third_party/deband-LICENSE.txt` and `LICENSES/Deband-MIT.txt` at the repository top. (libplacebo's deband, LGPL-2.1, is not used.)
- **Blue noise** (Christoph Peters, <https://momentsingraphics.de/BlueNoise.html>, `FreeBlueNoiseTextures.zip`,
  `Data/64_64/LDR_LLL1_0.png`), CC0 1.0: one channel as 4096 bytes in `src/nvn/vulkan/bluenoise64.inc` (`NXGLUE_DITHER`).
  Waiver and CC0 legal code: `third_party/bluenoise/LICENSE.txt`, `third_party/bluenoise/COPYING.txt`, also
  `LICENSES/BlueNoise-Peters-CC0.txt` at the repository top; source and checksums in `third_party/bluenoise/PROVENANCE`.

- **UI fonts** (`third_party/fonts/`, embedded as C arrays by `tools/bin2c`; `src/nvn/ui_font.c`), all SIL Open Font
  License 1.1 with no Reserved Font Name. Tiny5 is instanced and cut to ASCII (plus a few arrows and the degree sign) by
  `tools/fonts/mkfonts.py` from the google/fonts file, which keeps it under the OFL; Inconsolata Medium, Barlow Bold and Barlow Medium are
  the upstream static files, unmodified (UI i18n M1: Latin-1 and Latin Extended-A for the menu languages). Licence texts:
  `third_party/fonts/*-OFL.txt`, also in the top-level `LICENSES/`.
  - **Tiny5** (google/fonts `ofl/tiny5`, <https://github.com/Gissio/font_tiny5>), Copyright 2022-2024 The Tiny5 Project
    Authors: the debug overlay and the notices (`Tiny5-Regular.ttf`, the default instance).
  - **Inconsolata** (google/fonts `ofl/inconsolata`), Copyright 2006 The Inconsolata Project Authors: the menu and the
    setup / screen view text (`Inconsolata-Medium.ttf`, weight 500, width 100: the static file of the v3.000 release,
    <https://github.com/googlefonts/Inconsolata/releases>).
  - **Barlow** (google/fonts `ofl/barlow`, <https://github.com/jpt/barlow>), Copyright 2017 The Barlow Project Authors:
    menu titles (`Barlow-Bold.ttf`, google/fonts `ofl/barlow/Barlow-Bold.ttf`) and the AAA menu theme's text
    (`Barlow-Medium.ttf`, google/fonts `ofl/barlow/Barlow-Medium.ttf`, unmodified; the same `Barlow-OFL.txt`).

- **Overlay font ladder** (`third_party/fonts/`): two more pixel fonts, both CC0 1.0 (public domain dedication, no
  conditions; credit given as a courtesy): **m5x7** by Daniel Linssen (<https://managore.itch.io/m5x7>, `m5x7.ttf`, the debug
  overlay at 1080p and 4K) and **Pixel Operator** (16 px grid) by Jayvee Enaguas (`PixelOperator.ttf`, the overlay at 1440p).
  Texts: `third_party/fonts/m5x7-CC0.txt`, `PixelOperator-CC0.txt`, also in the top-level `LICENSES/`.

- **stb_truetype** (Sean Barrett, MIT or public domain), the copy Dear ImGui vendors (`third_party/imgui/imstb_truetype.h`),
  compiled privately into `src/nvn/ui_font.c` to bake the UI fonts' glyph atlases.

- **ProggyClean** (<http://www.proggyfonts.net>, `ProggyClean.ttf`), MIT, Copyright (c) 2004, 2005 Tristan Grimmer (the
  notice is in `third_party/imgui/imgui_draw.cpp`, section "Default font data"). It is Dear ImGui's embedded default font
  (41208 bytes, used by the in-game menu LAS Recomp draws through the library). The licence statement as Dear ImGui's repository
  carries it (docs/FONTS.md and the source notice, v1.91.9): `LICENSES/ProggyClean.txt`.

- **Power Moon Recomp** (formerly <https://gitlab.com/zzzarathustra-dev/power-moon-recomp>, no longer online; MIT,
  Copyright (c) 2026 Peiikai and Power Moon Recomp contributors). On this branch, `src/nvn/cmdbuf.c`'s command
  records in host arenas (`GFXHOST_CMD_ARENA`) take their design and most of their code from its
  `runtime/nvn/cmdbuf.c`, and CopyCommands copying the source lists' records follows the same file. Preparing a
  game's ShaderData programs in the background (`src/nvn/shader_prep.c`) follows its upstream commit cdbe05c
  ("shaders precompiled before the first start"); the Yaz0 decoding is the library's own (`src/nvn/agl_archive.c`). Licence: `LICENSE`
  (MIT; its copyright line for Power Moon Recomp contributors).

- **Super Odyssey PC Recomp** (<https://github.com/Simon3Sarkis/super-odyssey-pc-recomp>, MIT, Copyright (c) 2026
  Super Odyssey PC Recomp contributors, with Copyright (c) 2026 Peiikai (LAS Recomp) and Power Moon Recomp
  contributors). On this branch, the catch-up clock helper `include/gfxhost_catchup.h` (a bounded 60 Hz tick debt:
  at most 3 ticks per loop, debt clamped to [-1, +2] ticks, reset after a 100 ms gap or while inactive) takes its
  design and constants from its `runtime/gameplay_clock.h` (commits 6734b81 and d55a693), generalised to any period
  and step limit; `tests/core/t_core_catchup.c` follows its `tools/test_gameplay_clock.c`. Licence: MIT (its
  copyright lines).

- **EoWRecomp** (shkankin fork, <https://github.com/shkankin/EoWRecomp>, MIT, Copyright (c) 2026 Peiikai and Copyright (c)
  2026 EoWRecomp contributors). On this branch, two checks on depth / colour feedback snapshots in the Vulkan back end
  follow its commits 6ba840dd59 (a snapshot is reused only while its copy has the texture's size, format and aspect;
  `exec.c` resolve_feedback) and ae46b3de31 (a stencil-writing draw invalidates the depth-stencil snapshot;
  `exec_draw.c`), reimplemented from their descriptions in our own code. Licence: MIT (its copyright lines).

- **SuperMarioWonderRecomp** (BelmanteGu, <https://github.com/BelmanteGu/SuperMarioWonderRecomp>, now private; MIT,
  Copyright (c) 2026 BelmanteGu; later work in the josiahg2502-glitch and sasantos forks). On this branch, the NVN 55
  (SDK 16.2) device info values in `src/nvn/objects.c` (`GFXHOST_API_MAJOR=55`) are its read-out of the SDK 16.2
  driver (`runtime/src/nvn/nvn_device.cpp`); the Deferred binds in `src/nvn/cmdbuf.c` follow its finding that
  reading their arrays at recording is what one game needs (`runtime/src/nvn/nvn_binds.cpp`). Licence: MIT (its copyright line for BelmanteGu).

- **nxrt** (fedebuonco, <https://github.com/fedebuonco/nxrt>), The Unlicense (public domain dedication; its
  `third_party/` is not used and was not read). The Deferred binds' returned-buffer form in `src/nvn/cmdbuf.c`
  (`bind_deferred`: no array, x0 back as the buffer the game fills, its elements from buffer + 1) follows its
  `runtime/nvn/cmdbuf.c` `record_deferred` (c41d913, from f7bba14), and so does `nvnCommandBufferBindVertexBuffersDeferred`.
  No licence file is needed; credited here by choice.

## Vendored (`third_party/`)

| Component | Licence | Copyright | Used for |
|---|---|---|---|
| SMAA (`smaa/`) | MIT | 2013 Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez | anti-aliasing pass and its lookup textures |
| Dear ImGui 1.91.9 (`imgui/`: the core, the Vulkan, SDL3 and Metal backends (stock), the licence) | MIT | 2014-2025 Omar Cornut | the in-game menu LAS Recomp draws through the library (until it moves to the port) |
| Roboto Medium and M PLUS 1p Regular (`imgui/misc/fonts/`, as Dear ImGui ships them; licence texts beside them) | Apache-2.0; OFL-1.1 | Google (Roboto); M+ FONTS PROJECT (M PLUS 1p) | the ports' menu fonts, copied into their release folders |
| cwalk (`cwalk/`) | MIT | 2024 Leonard Iklé | path handling in the device rules files (`util/`) |
| xxHash (`xxhash/`) | BSD 2-Clause | 2012-2021 Yann Collet | hashing (shader and pipeline caches, captures) |
| bcdec v0.985 (`bcdec/`, <https://github.com/iOrange/bcdec> 80859ed, `bcdec.h` unmodified) | MIT (chosen of MIT / Unlicense) | 2022 Sergii Kudlai | BC1-BC7 CPU decode on upload where the GPU lacks BC (`src/nvn/texdec.c`, `NXGLUE_BC_DECODE`) |
| zstd 1.5.7, decompress side (`shared/third_party/zstd/` of the monorepo, the one copy in the tree, shared with sys-host) | BSD-3-Clause (of the BSD / GPLv2 dual licence, BSD chosen), `shared/third_party/zstd/LICENSE` | Meta Platforms, Inc. and affiliates | the shader index's reading of zstd-compressed game files (`src/nvn/zstd_dec.c`: unmodified sources, every external name renamed by `src/nvn/zstd_names.h`) |

Each component's licence file is in its folder.

## Build and run-time dependencies (not in this repository)

Vulkan-Headers (Apache-2.0 or MIT), Vulkan Memory Allocator (MIT, AMD), SDL3 (zlib), shaderc with glslang and
SPIRV-Tools (Apache-2.0), the system's Vulkan loader.

## References (no code taken)

- **kirikae** (MIT / Apache-2.0): its translator's descriptor windows (`crates/maxwell/src/translate.rs`) informed the
  storage-slot tracking; cited at the place in `src/nvn/maxwell/translate.c`.
- **MacNativeGames** (MIT, MacNativeGames contributors), and the D2R Mobile and deko3d code it carries: the rule for
  retiring overflow copies was taken as an idea; the code here is our own.
- **envytools**, **NVIDIA open-gpu-doc**, **deko3d** (zlib, fincs): Maxwell instruction and class documentation.
- **Khronos Data Format Specification** (ASTC chapter): `src/nvn/astc.c` derives from LAS Recomp (its `runtime/nvn/astc.c`), with this chapter as the reference; its output is checked
  against Arm's astcenc (Apache-2.0), whose code is not included.
- **lm3-recomp** (<https://github.com/linuxer32/lm3-recomp>, MIT / Apache-2.0, used under MIT; commit 5956df3): the idea
  of loading and storing a pass's stencil only when it is used (`crates/recomp-gfx-vulkan/src/gpu.rs`, `RenderPassKey`);
  `NXGLUE_DEBUG_TUNE=stencil_ops` in `src/nvn/vulkan/exec.c` is our own code.
- **SuperMarioWonderRecomp** (<https://github.com/BelmanteGu/SuperMarioWonderRecomp>): the idea of building shaders
  ahead of time (`src/nvn/shader_prep.h`).
- **Ryujinx** (MIT, see above), `src/Ryujinx.Graphics.Shader/Instructions/InstEmitAttribute.cs` (`Al2p`, `Ipa` with
  `Idx`, `Ald` "Phys") and `Decoders/InstDecoders.cs` (`InstAl2p`, `InstIpa`, `InstAld`): the semantics of AL2P and of
  attribute reads addressed by a register (`attr_load_indexed` in `src/nvn/maxwell/translate.c`, our own code).
- **Ryujinx** (MIT, see above), `src/Ryujinx.Graphics.Gpu` (`GraphicsConfig.FastGpuTime`, `GpuContext.GetTimestamp`):
  the "fast GPU time" option, the GPU timer divided by 256 so a game's own dynamic resolution sees a fast GPU
  (`GFXHOST_FAST_GPU_TIME`, `src/nvn/vulkan/exec.c`).
- **DKRecomp** (<https://github.com/Duduzinhoextrem/DKRECOMP> @ df6daff, MIT, Copyright (c) 2026 Eduardo Lima): the idea of
  keeping feedback snapshots by image shape (`runtime/gfx/vk_draw.c`), behind the snapshot slot choice in
  `src/nvn/vulkan/exec.c` (`NXGLUE_DEBUG_SHOT=snapshot_shapes`).
- **totk-pc-recomp** (<https://github.com/valentderah/totk-pc-recomp> @ ae30a61, MIT, Copyright (c) 2026 Valiantsin
  Dzerakh), `runtime/nvn_api_core.c` `devinfo`; **nx2android / nxnative** (MIT, seedds, @ bd979ce),
  `dm/gfx/nvn/hle_nvn.c` `g_devinfo`; and **DKRecomp** (MIT, see above), `runtime/gfx/nvn.c` `g_devinfo`: the
  device-info values measured on the X1 ("measured on hardware"), the same in all three at 0x02-0x5E. They are the
  table in `src/nvn/devinfo.h` (values only; the layout and the code are ours), pinned by
  `tests/core/t_core_devinfo.c` and `tests/data/nvn_queries.tsv`. **Ryujinx** (MIT, see above),
  `src/Ryujinx.Graphics.Gpu/Constants.cs` and `NvHostCtrlGpuDeviceFile.cs` (`GetCharacteristics`), was read as a
  cross-check of the entries that are hardware limits there (uniform buffers, colour targets, vertex and transform
  feedback buffers, viewports, L2 size); it has no NVN-level table.
- **lm3-recomp** (<https://github.com/linuxer32/lm3-recomp> @ 5956df3, MIT OR Apache-2.0, used under MIT, Copyright (c)
  2026 lm3-recomp contributors): the same fast GPU time in `crates/recomp-services/src/gpu.rs` (`gpu_time()`), read as
  a second reference for `GFXHOST_FAST_GPU_TIME`; and its `crates/recomp-gfx/src/maxwell/mod.rs` (`report()`) for
  occlusion counters that always report "visible" (`NXGLUE_DEBUG_TEST=occlusion_counts`). Only its non-shader code was read.

- **Power Moon Recomp** (formerly <https://gitlab.com/zzzarathustra-dev/power-moon-recomp>, no longer online; MIT,
  Copyright (c) 2026 Peiikai and Power Moon Recomp contributors): occlusion counters that always report "visible",
  with the same per-report value (0x10000) as its runtime (`NXGLUE_DEBUG_TEST=occlusion_counts`, `src/nvn/vulkan/exec.c`); written
  here, no code taken.
- **OdysseyRecomp** (rwwo8/OdysseyRecomp on GitHub, MIT): its note `docs/notes/triangle-vertex-overrun-2026-11-10.md`
  describes non-indexed draws that ask for more vertices than their vertex buffer holds; `draw_vertex_clamp` in
  `src/nvn/vulkan/exec.c` (`NXGLUE_DEBUG_FEATURE=-draw_clamp`) is re-implemented here from that description, no code taken.
- **Savage Wind Recomp** (<https://github.com/Revivedx/SavageWindRecomp> @ 0a5f9fd, 94acc5b, MIT, Copyright (c) 2026
  Revivedx and the Savage Wind Recomp contributors): the fixed-size object cache bug class it found and fixed; our own
  growable table in `src/nvn/vulkan/keytab.h`.
- **letsgo-recomp** (<https://github.com/raulzrrs/letsgo-recomp>, MIT, Copyright (c) 2026 raulzito12345rrs): the
  `LDC.64` fix for an address register that is also a destination (`src/nvn/maxwell/translate.c`), which came here
  with LAS Recomp's code.
- **OdysseyRecomp** (<https://github.com/rwwo8/OdysseyRecomp> @ 1947c50, MIT, Copyright (c) 2026 Odyssey Recomp
  contributors): the bug class of linear (pitch) render targets the CPU reads while the GPU draws into a separate image,
  and its fix of copying such targets back into guest memory after the submission. Re-implemented from its description,
  no code taken (`vk_lrt_*` in `src/nvn/vulkan/textures.c`).
- **Super Odyssey PC Recomp** (<https://github.com/Simon3Sarkis/super-odyssey-pc-recomp>, MIT): its notes on the same
  bug class (docs/FOG-READBACK.md, docs/POISON-READBACK.md: a GPU-drawn half-float linear texture that the game reads
  on the CPU, and that a first read waiting for the GPU costs a hitch). Our design differs (a per-target copy with no
  wait, not per-caller hooks); no code taken.
- **nathsou/nx** (<https://github.com/nathsou/nx>, a LAS Recomp derivative under LAS Recomp's MIT licence): named in
  `docs/CONTRACTS.md` as an allowed source of NVN API facts; nothing is taken from it so far.
- **super-odyssey-pc-recomp** (a499a6f, MIT, Copyright (c) 2026 Peiikai and Power Moon Recomp contributors): the finding
  that a vertex shader clamps `gl_PointSize` to the driver constant `c[0x0][0x610]` and that the constant must hold the
  largest point size (one game's fog level). `src/nvn/vulkan/drvconst.h` is written here from that description, not copied.

- **AGL shader archives** (the ShaderData `.szs` / `.sharcb` files of AGL-engine games): `src/nvn/agl_archive.c` follows a
  prose specification of the AGL shader-archive layout (with an addendum); no code taken. A separate reviewer studied an
  existing format tool and wrote the specification without code or the tool's identifiers; this code was written from
  that text alone. The Yaz0 and SARC containers were checked from bytes. No game data, name list or hash table is in this repository.

## Not used

No code from GPL-licensed emulators was used; design is from MIT sources (Ryujinx, kirikae) and our own black-box
measurement.

One idea came through a prose report: a separate reader wrote a description with no code, and the code here was
written from that description only (the end-of-submission host-visibility barrier,
`NXGLUE_DEBUG_FEATURE=compute_barrier` in `src/nvn/vulkan/exec.c`).
