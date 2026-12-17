# Third-party material in input-host

| What | Where | Licence | Notes |
|---|---|---|---|
| SDL3 | linked by `src/sdl` (`libinputhost_sdl.a`) and by `tests/sdl` (`t_keynames`: key-name tables only). Not vendored: no SDL source or header is in this repository. | zlib | https://libsdl.org. The core has no SDL (`make seam-check`). No `gamecontrollerdb` or other controller mapping database is included or read; device mappings come from SDL itself at run time. |
| Port input code (a port's runtime: names and default bindings) | `profiles/switch_layout.h` | MIT (our own code, same project) | The frozen copy of that code that served as test input (`tests/legacy/snap/`) was removed at the nxglue import; it is in the history only. |
| LAS Recomp (runtime fragments of the removed test snapshot) | history only | MIT, Copyright (c) 2026 Peiikai; text in `LICENSE.LASRecomp` | `LICENSE.LASRecomp` is kept for the history. |
| Ryujinx (Hid sixaxis state layout, design only) | `src/core/motion.c` layouts | MIT (Ryujinx Team and Contributors) | Layouts modelled from the MIT sources; no source file copied. |
| `tests/th.h`, `tools/gen_settings.sh` | same paths | MIT (sys-host, same owner) | Vendored from sys-host, kept identical by hash (`make vendor-check`, `tools/vendored.sha256`). |

No GPL-licensed code, no game or console data and no name tables are in this repository.
