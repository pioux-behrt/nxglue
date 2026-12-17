# input-host

A library of host input for static recompilations: gamepads, keyboard and mouse, touch, motion, rumble, player
slots, bindings and input scripts. The recompiled game's front end (for a Switch game: sys-host's hid module, or the
port's own glue) asks it for "player N's state"; input-host answers from whatever devices the host has. Its core is
console-neutral C11 with no SDL; an SDL3 back end is a separate library. MIT.

input-host is an independent project. It contains no game code, SDK headers or game data, and none may be added to
it. Input traces recorded from real play stay on the machine that made them (`tests/golden-local/`, git-ignored).

## Status

**Pre-release 0.2.3 (ABI 1; see CHANGELOG.md).** The core (M1: devices, policy single, shaping, bindings, scripts, rumble router, motion, pointer, settings) and the SDL3 back end (M2, `libinputhost_sdl.a`) are in. Not frozen before v0.3.0. The notes below are the M0 history (2026-11-13). What M0 added:

- `include/inputhost.h`: the public header (ABI 1, r0 draft: versions, errors, the player state, host table, config).
- `tests/legacy/`: the first port's input code (frozen snapshot) driven by fake pads and a virtual clock; 58 scenarios
  with golden logs. Removed at the nxglue import (with its snapshot); in the history only.
- `make seam-check`: the core names no SDL identifier, no guest or console API word and no sibling library.
- `tests/th.h`: the test harness, vendored from sys-host and kept identical by hash (`make vendor-check`).

Next milestone: M1, the core
with fake and replay back ends, single player, against these goldens.

`docs/STANDALONE.md`: input-host alone (what it needs, the minimal integration, `examples/minimal.c`).

## Build and test

```
make                 # build/libinputhost.a
make test            # unit tests, SDL3 tests, seam check, vendor check, abi and settings checks
```

The SDL3 tests need an SDL3 prefix (`SDL3_PREFIX`); without it they are skipped with a message.
