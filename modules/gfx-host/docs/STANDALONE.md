# gfx-host alone

gfx-host needs nothing else from nxglue: no core, no core/rt, no sys-host, no input-host. A port or runtime that has
its own Horizon services and its own input can adopt gfx-host first and the rest later (`make module-alone M=gfx-host`
builds and tests it from its own tree, `shared/` and an external prefix; `examples/minimal.c` is the shortest user).

## What it needs

- clang, GNU make, python3 (tests).
- One external prefix, `DEPS=<dir>`: `include/` with current Vulkan headers (1.4), `vk_mem_alloc.h` (VMA 3.x), SDL3 and
  shaderc headers; `lib/` with SDL3, the Vulkan loader and shaderc. Nothing else is read from outside the module: there
  is no system-wide default, so a build without `DEPS` stops at `vk_mem_alloc.h`.
- `settings_desc.h` and `setdesc_conformance.h` are not in the module: there is one copy, the framework's
  `shared/settings/` (framework CONTRACTS.md 5). The Makefile reads it from `SETDESC_INC` (default
  `../../shared/settings`); a build outside the monorepo sets `SETDESC_INC=<dir holding both>`.

## Minimal integration (the stage-A entry, `include/gfxhost.h`)

Link `build/<arch>/libgfxhost.a` (no `--whole-archive`) and `-lSDL3 -lvulkan -lshaderc_shared -lstdc++ -lpthread -lm`.

1. `gfxhost_create(&host, &init)`: `GfxhostHost` entries left NULL keep the library's defaults; `GfxhostHostInit` lists
   the guest memory regions (`gfxhost_guest_map` / `_resize` / `_unmap` change them later).
2. Bind the guest's NVN imports. A recompiled game imports two: `nvnBootstrapLoader` and `nvnDeviceGetProcAddress`.
   The port answers both: `nvnBootstrapLoader` returns its own `nvnDeviceGetProcAddress`, which returns a thunk per
   name; the thunk fills an `GfxhostArgs` view of the guest registers (x0-x8, v0-v7, the stack) and calls the
   `GfxhostProc` that `gfxhost_proc(inst, name)` gave. Every other NVN function goes through that lookup:
   `gfxhost_proc_count` / `gfxhost_proc_name` list the table (sorted). A runtime of its own does exactly this: two
   guest imports, one thunk per name, `gfxhost_proc` for the rest. A port on core/rt does none of it by hand:
   `core/rt/binders/nxglue_rt_nvn.h` (included once, after the port's `hle.h`) holds both lookups, one HLE row per
   entry point (the SDK's `include/gfx-host/gfxhost_procs.inc`, written from `gen/procs.txt`), the blocking entry
   points and the bind after `gfxhost_create`.
3. Window and frame rate: `gfxhost_window_open` / `gfxhost_window_ready` (`gfxhost_entry.h`) hand the library the
   port's window; `gfxhost_frame_rate_declare` says what the game targets.
4. Settings: the core reads no environment variable; pass them through `GfxhostHost.setting` (or the 1.0 API's
   `GfxhostSetting` list). `docs/SETTINGS.md` lists them.
5. `gfxhost_destroy` at the end.

The 1.0 API (`include/gfxhost_next.h`, `libgfxhost_b2.a` + `libgfxhost_util.a`, `GFXHOST_HOST_ABI`) is the long-term
entry; `docs/CONTRACTS.md` holds the per-call contracts.

## Optional bridges (not needed)

`nxglue` binders in `core/binders` (`nxglue_gfxhost.h`) wrap these calls for core/rt; a port that does not use core/rt
never includes them. The other libraries appear in gfx-host's headers only as comments and as neutral seams the port
binds: `host_notice.h` (a notice sink any library or the port can post to) and the menu rows that another library owns
(for example the stick deadzone, `gfxhost_menu.h`: the port gets and sets the value on input-host or leaves the row
off). Nothing includes or links input-host or sys-host.

## Example

`make example DEPS=<prefix>` builds and runs `examples/minimal.c`: create, look up `nvnDeviceInitialize`, destroy. It
needs no GPU window.
