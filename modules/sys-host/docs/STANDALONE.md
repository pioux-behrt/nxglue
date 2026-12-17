# sys-host alone

sys-host needs nothing else from nxglue: no core, no core/rt, no gfx-host, no input-host. It has no graphics or input
back end of its own, so a port that keeps its own renderer and pads can adopt it for the Horizon services
(`make module-alone M=sys-host` builds and tests it from its own tree and `shared/`; `examples/minimal.c` is the
shortest user).

## What it needs

- A C11 compiler, GNU make, POSIX threads. No external prefix, no SDL, no Vulkan. (`abi-check` also uses clang,
  g++ and arm-linux-gnueabihf-gcc when installed; each one missing is skipped.)
- `settings_desc.h` is not in the module: there is one copy, the framework's `shared/settings/` (framework
  CONTRACTS.md 5). The Makefile reads it from `SETDESC_INC` (default `../../shared/settings`); a build outside the
  monorepo sets `SETDESC_INC=<dir holding it>`.

## Minimal integration

Link `build/libsyshost.a` and `-lpthread -lm`; include `include/syshost.h`.

1. Fill a `SyshostHost` (`size`, `abi = SYSHOST_ABI`; `fatal`, `guest_alloc`, `guest_free`, `g2h` are the ones to
   give first; events, shared memory, UI and pad callbacks are optional and a missing one answers "not available").
2. `syshost_create(&cfg, &inst)` with `SyshostConfig` (`guest_abi` = `SYSHOST_GUEST_LP64` or `_ILP32`; `audio_sink`
   NULL = silent; `settings_prefix` = the port's env prefix, NULL = `SYSHOST_` names only).
3. In the port's service-call path: `syshost_service_open(inst, name)` returns an object id, or 0 when sys-host does not
   implement that service (the port keeps its own handler for those). Then `syshost_object_request(inst, object, &req,
   &resp)` for each command and `syshost_object_release` at the end of the object. `CONTRACTS.md` section 3 lists
   what each service answers.
4. Audio: give an `SyshostAudioSink` (open / submit / queued / period / close) for a real device, or leave it NULL.
5. `syshost_destroy` at the end.

## Optional bridges (not needed)

`core/rt/bridge` connects sys-host's pad poll to input-host and `core/binders/nxglue_syshost.h` wraps the calls for
core/rt. Both are the other direction (they name sys-host; sys-host names neither). The only mention of gfx-host
is a comment: the dump bits (`syshost_dump.h`) keep the values of gfx-host's `GFXHOST_SETUP_DUMP_*`, and
`t_dump.c` compares them with literal numbers, not with its header.

## Example

`make example` builds and runs `examples/minimal.c`: create with a tiny host table, open one service name, destroy.
