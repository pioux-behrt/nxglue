# cwalk 1.2.9 (vendored)

`cwalk.c`, `cwalk.h` and `LICENSE.md` from cwalk v1.2.9 (Leonard Iklé, MIT), commit
f45a23a13abf39d94b347d7c83810eca26a5a8d0, unmodified (`include/cwalk.h` and `src/cwalk.c` upstream).

Used only by the port-side helper `gfxhost_util` (never by the core, which opens no files and joins no paths):
joining `replace=` paths in the rules text to the rules file's `base_dir`, refusing absolute paths and `..`
segments, with Windows drive / UNC handling for later platforms (CONTRACTS §1.11, Q42). Its `cwk_*` symbols are
kept out of the port's namespace with the rest of the bundled code (PLUGINS Symbols, N4.4).
