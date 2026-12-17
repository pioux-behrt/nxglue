# input-host alone

input-host needs nothing else from nxglue: no core, no core/rt, no sys-host, no gfx-host. Its core is console-neutral
C11 with no SDL; the SDL3 back end is a separate archive. A port with its own front end (its own HID code) can adopt
it for gamepads, keyboard and mouse, bindings, shaping, rumble and scripts (`make module-alone M=input-host` builds
and tests it from its own tree and `shared/`; `examples/minimal.c` is the shortest user).

## What it needs

- A C11 compiler, GNU make, POSIX threads. The core needs no external prefix.
- The SDL3 back end (`make sdl`, `libinputhost_sdl.a`) and its tests need `SDL3_PREFIX=<dir>` (headers + libSDL3.so);
  without it those tests are skipped with a message and the rest of `make test` runs.
- `tests/th.h` is a vendored copy (`make vendor-check`; comparing it with the sibling sys-host checkout is optional
  and skipped when it is absent).
- `settings_desc.h` is not in the module: there is one copy, the framework's `shared/settings/` (framework
  CONTRACTS.md 5). The Makefile reads it from `SETDESC_INC` (default `../../shared/settings`); a build outside the
  monorepo sets `SETDESC_INC=<dir holding it>`.

## Minimal integration

Link `build/libinputhost.a` (and `libinputhost_sdl.a` + SDL3 for real devices) and `-lpthread -lm`; include
`include/inputhost.h`.

1. `InputhostHost` (`size`, `abi = INPUTHOST_ABI`; every callback optional) and `InputhostConfig` (`max_players` 1..8,
   `layout` NULL = position names, `port_prefix` for the port's env alias).
2. `inputhost_create(&cfg, &ih)`. Add a device back end: the SDL3 one (`include/sdl/inputhost_sdl.h`) or the port's own
   through `include/inputhost_backend.h`. With none, the slots stay empty.
3. Each presented frame: `inputhost_frame(ih, frame_no)`. When the game asks for a pad: `inputhost_player_state(ih,
   player, &state)` (wait-free, any thread) and `inputhost_player_info`; rumble and settings have their own calls.
4. `inputhost_destroy`.

## Optional bridges (not needed)

`core/binders/nxglue_inputhost.h` / `nxglue_menu.h` and `core/rt/bridge/input.c` (sys-host's pad poll to input-host)
name input-host; input-host names none of them (`make seam-check` and `tools/deny-words.txt` enforce it).

## Example

`make example` builds and runs `examples/minimal.c`: create one player slot with no back end, step one frame, read a
neutral state, destroy.
