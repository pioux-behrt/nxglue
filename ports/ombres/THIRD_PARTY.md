# Third-party code

| Component | Licence | Copyright | Where, what for |
|---|---|---|---|
| LAS Recomp, Power Moon Recomp, Le Vaillant Petit Champignon | MIT | Peiikai; Power Moon Recomp contributors; its contributors | the recompiler and runtime this port comes from (`LICENSE`) |
| guest-lifter (nxglue monorepo) | MIT | Peiikai (LAS Recomp); Power Moon Recomp contributors; ombres-recomp and guest-lifter contributors | the nxglue monorepo `tools/guest-lifter/` (not vendored): the AArch64 lifter (`make gen`, the setup build's generator), the CPU headers and the dispatch / profiler runtime |
| Ryujinx | MIT | Ryujinx Team and Contributors | service command tables and behaviour (`runtime/services/`) follow Ryujinx's; the audio renderer lives in sys-host (`third_party/ryujinx/LICENSE.txt`) |
| Dear ImGui 1.91.9 | MIT | 2014-2025 Omar Cornut | gfx-host's `third_party/imgui/` (compiled into this port from the nxglue tree): menus and the setup page |
| Roboto Medium | Apache-2.0 | 2011 Google Inc. | gfx-host's `third_party/imgui/misc/fonts/`: the menu font (`Roboto-LICENSE.txt`) |
| M+ 1p Regular | OFL-1.1 | 2016 The M+ Project Authors | gfx-host's `third_party/imgui/misc/fonts/`: the fallback for the game's system font when no TrueType sans font is found (`MPLUS1p-OFL.txt`) |
| SMAA | MIT | 2013 Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez | the SMAA pass lives in gfx-host (`third_party/smaa/` there: licence text) |
| AMD FidelityFX Super Resolution 1 | MIT | 2021 Advanced Micro Devices, Inc. | `third_party/fsr/`: kept from the lineage; the FSR 1 passes now live in gfx-host |
| ReTri | MIT | 2026 Peiikai | github.com/peiikai/ReTri b6f2e62: EoW 1.1.0 addresses and methods, re-implemented (not copied): frame mode (`runtime/gfxhost/om_framemode.c`), tilt-shift depth of field (`runtime/hle/om_tilt.c`), Aspect ratio Fill (patch rows on the library's `nxglue_wide.h`); sites in `tools/game_patches.tsv` |

gfx-host, linked as a library, lists its own third-party code in its `THIRD_PARTY.md`.

Build dependencies, not in this repository: Vulkan headers and loader, Vulkan Memory Allocator (MIT), SDL3 (zlib),
shaderc (Apache-2.0), FFmpeg (LGPL, for the game's movies; dynamically linked shared libraries only, never a GPL or
nonfree build: the pinned Windows build from `tools/fetch_ffmpeg_windows.ps1` is LGPL-3.0-or-later, the source build
from `make deps-windows` LGPL-2.1-or-later).
