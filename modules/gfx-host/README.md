# gfx-host

A library that implements the Nintendo Switch's NVN graphics API on Vulkan, for static recompilations that replace
NVN at the API level (`nvnBootstrapLoader` / `nvnDeviceGetProcAddress`). The recompiled game calls NVN as it would
on the console; gfx-host records the commands, translates the Maxwell shaders to SPIR-V and runs them on the host's
Vulkan driver. MIT.

gfx-host is an independent project. It is not affiliated with, endorsed by or sponsored by Nintendo or NVIDIA. It
contains no Nintendo code, SDK headers, shaders, textures or other game data, and none may be added to it: game data
stays with each port and on the player's own device.

## Status

Work in progress. The API is not stable yet: `GFXHOST_HOST_ABI` changes whenever `GfxhostConfig`, `GfxhostHost` or
the calls change, and a port must be built against the same version.

- The code started as the NVN runtime of [LAS Recomp](https://github.com/peiikai/LASRecomp) (a Switch recompilation, MIT)
  and still keeps LAS Recomp's file layout, so LAS Recomp's changes port across as mechanical diffs (`UPSTREAM.md` says which LAS Recomp
  commits are in).
- Tested on Linux: x86_64 with RADV, and aarch64 boards with Arm's Mali driver (libmali), PanVK and Turnip. There is
  no Android, Windows or macOS build (LAS Recomp's Android code is not carried here).

## Layout

- `include/gfxhost.h`: the stage-A host API (frozen; `tests/abi/stage_a.sha256`).
- `include/gfxhost_next.h`, `include/gfxhost_vulkan.h`: the current host API (`GFXHOST_HOST_ABI`): instance,
  configuration, guest memory regions, presentation, the Vulkan handshake. Backend-neutral except
  `gfxhost_vulkan.h`.
- `include/gfxhost_util.h`: optional port helpers (`libgfxhost_util.a`): settings from the environment with a port
  prefix, the settings table, device rules files, the shader cache folder.
- `src/nvn/`: the NVN object model, command recording, textures, presentation. `src/nvn/maxwell/`: the Maxwell shader
  translator. `src/nvn/vulkan/`: the Vulkan executor. `src/api/`: the host API. `src/capture/`: capture and replay.
- `src/settings/settings.tsv`: every `GFXHOST_*` setting the core reads; `docs/SETTINGS.md` is generated from it.
- `tools/`: code generators, the ABI and symbol checks, the device-profile tools, the varyings tests, capture and
  replay.
- `tests/`: unit tests (`b2`, `b2lib`, `util`, `core`), the capture/replay tests, ABI checks.
- `third_party/`: vendored code, each with its licence (`THIRD_PARTY.md`).

## Build

Needs clang, GNU make, and a prefix with current Vulkan headers (1.4), `vk_mem_alloc.h` (VMA 3.x), SDL3 and shaderc
headers. LAS Recomp's `tools/linux/build_deps.sh` builds such a prefix from the public release tarballs; the versions
used here are Vulkan-Headers 1.4.350.1, VMA 3.3.0, SDL3 3.4.16 and shaderc 2026.3.

```
make DEPS=<prefix>                               # native: build/<arch>/libgfxhost.a
make ARCH=aarch64 DEPS=<prefix> SYSROOT=<dir>    # cross build (clang --target)
make DEPS=<prefix> build/<arch>/libgfxhost.a build/<arch>/libgfxhost_port.a  # what a port links
make test-b2-lib DEPS=<prefix>                   # unit tests (no GPU needed for most; the rest skip)
make abi-check settings-check nm-check symcheck  # header, settings table and symbol checks
make shared DEPS=<prefix>                        # optional: build/<arch>/libgfxhost.so.0
make glibc-check DEPS=<prefix>                   # the release floor (below)
```

`libgfxhost.a` needs no `--whole-archive`: its NVN entry points are in a generated name table (`gfxhost_proc`).

Everything is compiled with `-fPIC -fvisibility=hidden -fno-semantic-interposition`: only the `GFXHOST_API` calls
(and the stage-A names of `include/gfxhost.h`) have default visibility. `libgfxhost.a` is the library ports link;
`make shared` also links the same objects into `libgfxhost.so.0`, whose version script (`tools/libgfxhost.map`)
exports only the public `gfxhost_` names, all in the version node `GFXHOST_0`, and checks that its export list is
exactly `libgfxhost.a`'s public API (`tools/symcheck.sh --dynamic`). The symbols the core still needs from the port
stay undefined in it; the executable has to export them (`-rdynamic`).

## Release floor

Releases run on glibc 2.35 and libstdc++ from GCC 12 (`GLIBCXX_3.4.30`, `CXXABI_1.3.13`) or newer: Ubuntu 22.04,
Debian 12, Raspberry Pi OS, Batocera, ROCKNIX. The Makefile's `FLOOR_GLIBC`, `FLOOR_GLIBCXX` and `FLOOR_CXXABI` hold
these numbers. `make glibc-check` (part of `release-check`) has two parts:

- the archives (`libgfxhost.a`, `libgfxhost_b2.a`, `libgfxhost_util.a`) may not reference a name glibc added after
  2.35: the `__isoc23_*` names that glibc 2.38+ headers put in place of `strtol` and `scanf`, `strlcpy`, `strlcat`,
  `arc4random` and the others listed in `tools/glibc_check.sh`. `src/glibc_floor.h`, included ahead of every
  library source, turns the `__isoc23_*` redirects off, so this part also holds for a build on a newer system;
- the linked files (`libgfxhost.so.0`, and the capture tools and test binaries already built) may not need a
  `GLIBC_`, `GLIBCXX_` or `CXXABI_` version above the floor. A newer glibc can give an old function a new version
  (`fmod@GLIBC_2.38`), so link release binaries in the floor environment.

`tools/glibc_check.sh --table --elf <files or dirs>` prints the highest versions each file needs, and fails on
nothing.

The floor environment is an Ubuntu 22.04 container with clang 18 from apt.llvm.org (`tools/floor-env/Containerfile`;
packages from the Ubuntu archives and apt.llvm.org only). It builds x86_64 natively and aarch64 with
`clang --target` against Ubuntu 22.04's arm64 packages, as `make ARCH=aarch64` does elsewhere:

```
tools/floor-env/floor.sh build                                   # the image (podman, else docker)
FLOOR_MOUNTS=<deps dir> tools/floor-env/floor.sh run make DEPS=<prefix> all b2-lib glibc-check
FLOOR_MOUNTS=<deps dir> tools/floor-env/floor.sh run make ARCH=aarch64 DEPS=<aarch64 prefix> all b2-lib glibc-check
```

`floor.sh run` mounts the current directory and each `FLOOR_MOUNTS` directory at the same path and runs as the
calling user. The bundled libraries count too: a `libshaderc_shared.so.1` built on a newer system needs that
system's glibc. `tools/floor-env/build-shaderc.sh <src> <x86_64|aarch64> <prefix>` builds it in the floor
environment (shaderc, glslang, SPIRV-Tools and SPIRV-Headers sources side by side in `<src>`); the result needs
`GLIBC_2.29` and `GLIBCXX_3.4.29`. SDL3 3.4.16 as LAS Recomp bundles it needs `GLIBC_2.34` and no libstdc++.

## Versions

Releases are tagged `vMAJOR.MINOR.PATCH`, the same numbers as `GFXHOST_LIB_VERSION_*` in `include/gfxhost_next.h`
(`make release-check TAG=v0.2.0` checks both, and that the tree is clean). Until 1.0 a minor release may change the
API; `GFXHOST_HOST_ABI` says when a port must be rebuilt. Every build carries a version string
(`gfxhost_version_string()`, also the first `[gfx-host]` log line and the usage manifest's `library` line):
`0.2.0` for the release itself, `0.2.0-dev.14+g1a2b3c4d5e6f` for a build 14 commits after it (`.dirty` with
uncommitted changes), `0.2.0+g1a2b3c4` from a source archive. `make version` prints it.

## Settings

The core reads no environment variables. A port passes settings by name (`GFXHOST_<X>`), usually through
`gfxhost_util_settings_from_env_spec`, which also accepts the port's own prefix (`<PREFIX>_<X>` or
`<PREFIX>_VK_<X>`). `docs/SETTINGS.md` lists every setting; `docs/CONTRACTS.md` §1.14 has the rules.

## Documentation

`docs/STANDALONE.md` (gfx-host alone: what it needs, the minimal integration, `examples/minimal.c`), `docs/CONTRACTS.md` (the host API: per-call contracts, state machines and limits), `docs/SETTINGS.md` (every
setting), `docs/CAPTURE.md` (frame capture and replay) and `docs/COUPLING.md` (how the code came off LAS Recomp's runtime:
nothing of it is left).

## Licence

MIT (`LICENSE`). The NVN core in src/nvn/ derives from LAS Recomp (about two thirds of that directory, about 40% of all code), Copyright (c) 2026 Peiikai, MIT (`LICENSE.LASRecomp`).
Code from other projects, and projects used as references, are listed in `THIRD_PARTY.md`.
