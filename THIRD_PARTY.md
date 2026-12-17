# Third-party material in nxglue

nxglue is MIT (LICENSE). Each part lists what it carries in its own file; those files are the record:

| Part | File | In short |
|---|---|---|
| gfx-host | `modules/gfx-host/THIRD_PARTY.md` | derives from LAS Recomp (MIT, Peiikai), LASRecompAndroid (MIT), Power Moon Recomp (MIT, `src/nvn/cmdbuf.c`), Ryujinx translator parts (MIT); vendors SMAA, Dear ImGui 1.91.9, cwalk, bcdec (MIT), xxHash (BSD-2-Clause); FSR1 (MIT, AMD); Arm ASR (MIT, AMD + Arm, `third_party/arm-asr/`, text also in `LICENSES/Arm-ASR-MIT.txt`); SGSR2 and GSR 1 (BSD-3-Clause, Qualcomm, `third_party/sgsr2/`, `third_party/gsr1/`, text also in `LICENSES/Snapdragon-GSR-BSD-3-Clause.txt`); Deband (MIT, Niklas Haas, via ReShade, `third_party/deband/`, text also in `LICENSES/Deband-MIT.txt`); blue noise (CC0 1.0, Christoph Peters, `third_party/bluenoise/`, text also in `LICENSES/BlueNoise-Peters-CC0.txt`); XeGTAO (MIT, Intel, `third_party/xegtao/`, text also in `LICENSES/Intel-XeGTAO-MIT.txt`); FSR 3.1.4 upscaler (MIT, AMD FidelityFX SDK v1.1.4, `third_party/fidelityfx-fsr3/`, text also in `LICENSES/AMD-FidelityFX-SDK-MIT.txt`; its offline generator tools/ffxperm uses glslang and SPIRV-Reflect, Apache-2.0); Tiny5, Inconsolata, Barlow (SIL OFL 1.1, the UI fonts, `third_party/fonts/`); m5x7 (Daniel Linssen) and Pixel Operator (Jayvee Enaguas), both CC0 1.0, the overlay font ladder; ProggyClean (MIT, ImGui default font) |
| sys-host | `modules/sys-host/THIRD_PARTY.md` | M PLUS 1p font (SIL OFL 1.1, `third_party/fonts/`, text also in `LICENSES/MPLUS1p-OFL.txt`); DejaVu Sans Bold letters inside the button-prompt font (Bitstream Vera / DejaVu licence, `LICENSES/DejaVu-LICENSE.txt`); stb_vorbis (public domain / MIT); the setup screen's art and music (ours, CC BY 4.0, `LICENSES/CC-BY-4.0.txt`) |
| input-host | `modules/input-host/THIRD_PARTY.md` | SDL3 (zlib, linked, not vendored); Ryujinx (MIT, layouts only); `LICENSE.LASRecomp` kept for the history |
| guest-lifter | `modules/guest-lifter/PROVENANCE.md`, `MANIFEST.sha256` | LAS Recomp (MIT), Power Moon Recomp (MIT), port A (MIT): the chain and each file's origin; glgen vendors capstone 5.0.9 (BSD-3-Clause) and LLVM's Itanium demangler (Apache-2.0 WITH LLVM-exception, `glgen/third_party/llvm-demangle`), both in `glgen/NOTICE` |
| audio-host | `modules/audio-host/THIRD_PARTY.md` | libopus 1.5.2 (BSD-3-Clause, vendored in `third_party/opus/`, `COPYING` and `AUTHORS` beside it); Ryujinx (MIT, service layouts only); the CTR voice engine after UprisingRecompiled zakuro-core (MIT, fearkov, `src/core/ctr_*`, text in `LICENSES/zakuro-gpu-MIT.txt`) |
| core | `core/LICENSE` | our own code (MIT) |
| core/rt | `core/rt/THIRD_PARTY.md` | our own code (MIT), rewritten from the ports' runtimes (LAS Recomp, Power Moon Recomp, port A; MIT); TIPC layout after SuperMarioWonderRecomp (MIT) |
| app package (not in this tree) | `tools/ports/gamedata-pkg.pin` | the game-data plug-in nxglue-gamedata-pkg (ours, MIT; its own repo, built at the pinned commit by `tools/ports/gamedata-pkg.sh`) in `usr/bin/plugins/`, with its `LICENSE` and `THIRD_PARTY.md` (nxrt, Unlicense, credited) as `usr/bin/licenses/nxglue-gamedata-pkg-*`; Windows build (`gamedata-pkg.sh build <src> x86_64-windows`, for the Windows package): `nxglue-gamedata-pkg.dll` plus `COPYING.mingw-w64.txt` (mingw-w64 start-up code linked into it, ZPL 2.1); Android build (`gamedata-pkg.sh build <src> aarch64-android`, for the APK): `libnxglue-gamedata-pkg.so` in the native library folder (bionic, linked against the NDK sysroot slice: see its row); no keys (owner 12-12) |

Fonts at a glance (each part's file has the full record): Pixel Operator by Jayvee Enaguas (CC0 1.0,
`modules/gfx-host/third_party/fonts/`, text in `LICENSES/`); Roboto Medium (Apache-2.0, Google) as Dear ImGui ships it
in `modules/gfx-host/third_party/imgui/misc/fonts/`, its licence text beside it; m5x7, Tiny5, Inconsolata, Barlow,
DejaVu and M PLUS 1p as listed below and in the parts' files.

`LICENSES/` holds licence texts that must travel with binaries: the OFL of each embedded font (M PLUS 1p, Tiny5, Inconsolata, Barlow), the CC0 texts of m5x7 and Pixel Operator, the DejaVu (Bitstream Vera) licence, the ProggyClean statement (MIT, as Dear ImGui carries it), the Arm ASR licence (MIT, `Arm-ASR-MIT.txt`) the SGSR2 and GSR 1 licence (BSD-3-Clause, `Snapdragon-GSR-BSD-3-Clause.txt`), the Deband licence (MIT, `Deband-MIT.txt`), the blue-noise CC0 waiver and legal code (`BlueNoise-Peters-CC0.txt`), the AMD FidelityFX SDK licence (MIT, `AMD-FidelityFX-SDK-MIT.txt`), the Intel XeGTAO licence (MIT, `Intel-XeGTAO-MIT.txt`), the zakuro licence (MIT, `zakuro-gpu-MIT.txt`, the PICA200 front end), and the glslang and SPIRV-Reflect licences of the FSR 3.1 permutation tool (`glslang-LICENSE.txt`, `SPIRV-Reflect-Apache-2.0.txt`), and the AOSP notices of the Android NDK sysroot's crt objects that Android binaries carry (`Android-NDK-sysroot.txt`).

`docs/ART-AND-MUSIC.md` is the record for our art and music (CC BY 4.0, nxglue contributors), the attribution line, the font census (every font in the tree, its licence and holder line) and the style credits.

The nxglue logo, mark and favicon (`docs/logo/`, `docs/favicon.ico`, the window icon `core/src/window_icon.inc`) are ours (CC BY 4.0, nxglue contributors); the letter outlines derive from Barlow (SIL OFL 1.1).
`make check` (tools/licence_check.sh) fails when a module's `third_party/` holds a directory its THIRD_PARTY.md does
not name.

Build and run-time dependencies are not in this repository: zig (MIT, the compiler), SDL3 (zlib), Vulkan-Headers (Apache-2.0 or MIT), Vulkan
Memory Allocator (MIT), shaderc with glslang and SPIRV-Tools (Apache-2.0), the system's Vulkan loader, and FFmpeg (LGPL-2.1+ or GPL, loaded at run time by the sys-host movie library, never linked or shipped). A package that
bundles any Apache-2.0 component also carries its NOTICE (a packaging step, not done here).

Android builds (windows-android plan A1) add two pinned downloads, installed by `tools/ci/build-deps.sh --android` and not in
this repository: the Android NDK r30 bionic sysroot slice (headers, API 30 aarch64 stubs and crt objects; AOSP Apache-2.0 and
BSD, generated Linux UAPI headers, MIT / ISC / MPL-2.0 / Unicode parts; read 12-15 from the NDK's own sysroot NOTICE: every
component is open source, so the Android SDK License Agreement 3.5 leaves it under those licences and the slice may be
redistributed; its NOTICE travels with the Android package, the crt notices are also in `LICENSES/Android-NDK-sysroot.txt`),
and the SDK build-tools r37 (aapt2, d8, zipalign, apksigner; Android SDK License Agreement, used on the build box for the APK
steps and never shipped or redistributed). zig's own libc++ (Apache-2.0 WITH LLVM-exception) is linked into Android C++ code,
as zig does on every target; the NDK's libc++ is not used.

## Clean-room statement

No code from GPL-licensed emulators was used; design is from MIT sources (Ryujinx, kirikae) and our own black-box
measurement. Where
an open project's behaviour was studied it is named in the part's THIRD_PARTY file under "References (no code
taken)". File formats with no permissively licensed reference are written from prose specifications that contain no
code. No leaked material (source code, symbol maps, names from leaks) is used. No game or console data is in the
repository: names a port needs are read at build time from the user's own dump and never committed.
