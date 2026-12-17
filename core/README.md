# nxglue

The shared port glue for recompiled games on the host libraries (gfx-host, sys-host, input-host). A port keeps only
what is unique to its game; the code every port used to copy lives here, behind hooks.

The core of the nxglue framework (framework version `0.3.0-dev`, `NXGLUE_CORE_ABI 1`). Stage 1: the SDL3 window, the
event loop on the main thread with a bounded drain, the one quit sequence, and the binders that wire gfx-host,
sys-host, input-host and the in-game menu into it. Later: the pre-boot flow (setup, folder picker, loading screen);
the runtime core (kernel, IPC, loader) is `core/rt`, a second library with its own contract.

- `include/nxglue.h`: the API. `CONTRACTS.md`: what a test may rely on.
- `binders/nxglue_gfxhost.h`, `nxglue_syshost.h`, `nxglue_inputhost.h`, `nxglue_menu.h`: header-only binders,
  compiled in the port's own file (CONTRACTS 8). The library itself includes SDL3 only and links no module.
- MIT (LICENSE).

## Build and test

```
make SDL3_PREFIX=<prefix with include/SDL3 and lib/libSDL3.so>     # build/libnxglue.a
make test                                                          # G0: unit, SDL, binder tests; abi, seam, cross
                                                                   # checks; symbol audit
```
Linux x86_64 and aarch64 are built and tested; Windows (zig, x86_64-windows-gnu) and Android (zig, aarch64-linux-android.30 against the pinned NDK sysroot slice, `tools/ci/build-deps.sh --android`) are cross-built and compile-checked (`make xos-win`, `make xos-and`); macOS is not checked yet.

## Use (a port's window file)

```c
#include "nxglue.h"
#include "nxglue_gfxhost.h"     // -I<nxglue>/core/binders and each module's include dir
#include "nxglue_syshost.h"
#include "nxglue_menu.h"        // (includes nxglue_inputhost.h)

static void save(void *c) { my_settings_save(); }

int main(void) {
    NxglueConfig cfg = {.size = sizeof cfg, .abi = NXGLUE_CORE_ABI, .app_name = "my-port"};
    cfg.hooks = (NxglueHooks){.size = sizeof(NxglueHooks), .quit_save = save /* the port's own hooks first */};
    nxglue_syshost_bind(&cfg.hooks);                  // the quit flag, terminate
    nxglue_inputhost_bind(&cfg.hooks);                // events, focus, frames, rumble stop
    nxglue_menu_bind(&cfg.hooks, NULL);               // the menu feed and its Quit
    nxglue_gfxhost_bind(&cfg.hooks);                  // quit_backend = gfxhost_quit
    nxglue_init(&cfg);                                // first: every quit request now has a path
    /* later: nxglue_inputhost_set(ih); nxglue_menu_set(gfxhost_inst); */
    NxglueWindowConfig win = {.size = sizeof win, .w = 1280, .h = 720};
    nxglue_window_open(&win);                         // main thread
    GfxhostWindow w = nxglue_gfxhost_window(my_overlay);
    /* gfxhost_window_open(inst, &w); boot the game on its own threads */
    for (;;) { int reboot = nxglue_run(); /* tear down, boot again */ (void)reboot; }
}
```
A quit (window closed, the menu's Quit, the outside flag) runs `quit_save`, `sync`, `quit_stop_outputs`,
`quit_backend`, then `terminate`, with a watchdog. `nxglue_run` returns only for a reboot.
