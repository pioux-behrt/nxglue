# nxglue for developers

The player-facing README is [../README.md](../README.md). This page is the library and build side: the repository layout, how to build from source and the dependencies. Contributing: [../CONTRIBUTING.md](../CONTRIBUTING.md).

nxglue is the app, and also the set of libraries its games are built on. This repository holds the host libraries a game port links, the port glue between them, and the build-time tools a port runs:

- `core/`: `libnxglue.a`, the port glue (window, event loop, quit sequence), linking no module; `core/binders/`:
  header-only glue between core and the modules, compiled in the port.
- `modules/gfx-host`: the NVN graphics API on Vulkan. `modules/sys-host`: the console OS services (front end + back
  ends). `modules/audio-host`: the audio services (renderer, audio out, Opus decoder), which sys-host forwards to.
  `modules/input-host`: controllers, bindings, rumble, motion, pointer.
- `modules/guest-lifter`: the AArch64 / AArch32 lifter a port generates its code with (`glgen`, a C++ program built here; build time only) and the CPU runtime the generated code runs on.
- `shared/settings`: the settings-descriptor format the libraries share.
- `ports/`: the ports the `nxglue` app holds, one folder per port (`ports/<code>/`: profiles, hook tables, warp and
  game-specific code, shader variant lists), all compiled into the one executable; `ports/GAMES.md` lists them.

Version: see `VERSION`. Each part keeps its own version, ABI number, CHANGELOG and CONTRACTS file;
`make abi` prints them. The framework rules are in CONTRACTS.md; docs/ has the architecture, the history and the
porting notes.

## Build

```
make SDL3_PREFIX=<sdl3 prefix> DEPS=<gfx-host deps prefix>    # core + modules
make test SDL3_PREFIX=... DEPS=...                           # core and module tests
make check                                                   # framework rules (layers, deny patterns, licences, shared copies, versions)
make abi                                                     # versions, ABIs, CONTRACTS revisions
make -C modules/<module> ...                                 # one module alone (see its README)
```

Dependencies (not in this repository; install them from your distribution or their upstream releases). "Build" means
needed to build the libraries, a port or the app; "test" only to run `make check` and `make test`; "run time" on the
player's machine.

| Dependency | Needed for | Used by | Licence |
|---|---|---|---|
| zig 0.17.0 (the C and C++ compiler, `zig cc`; fetched and checked by `tools/sdk/fetch-zig.sh`) | build | every part, and a port's generated code | MIT |
| SDL3 | build, run time | core, gfx-host, sys-host, audio-host, input-host (window, input, audio back ends) | zlib |
| Vulkan-Headers | build | gfx-host | Apache-2.0 or MIT |
| the system's Vulkan loader and driver | run time (link at build) | gfx-host | Apache-2.0 (loader) |
| Vulkan Memory Allocator (VMA) | build | gfx-host | MIT |
| shaderc (with glslang and SPIRV-Tools) | build, run time (gfx-host translates shaders when a game runs) | gfx-host | Apache-2.0 |
| FFmpeg (avutil, swscale, avcodec, avformat) | run time, optional (loaded with `dlopen`) | sys-host (movies) | LGPL-2.1+ or GPL, depending on the build; never linked or shipped by nxglue |
| Python 3 | test only: `make check`, `make test` and the generator-table scripts of gfx-host and sys-host. No Python runs in a build, and none ships or runs on a player's machine. | tools/, tests/ | PSF-2.0 |
| the `capstone` and `lz4` Python packages | test only: guest-lifter's oracle and difference tests (the generator itself vendors capstone's ARM disassembler in C) | guest-lifter tests | BSD-3-Clause |

Code that is vendored (Dear ImGui, SMAA, bcdec, cwalk, xxHash, stb, zlib, zstd, libopus, capstone (ARM), fonts) is listed
with its licence in THIRD_PARTY.md.

A port includes `mk/nxglue.mk` with `NXGLUE_USE` (the parts it uses) and gets the include flags and the archives
(docs/porting.md).

