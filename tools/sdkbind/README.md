# tools/sdkbind: the SDK bind plan of a port's build

`sdkbind` matches the -host libraries' SDK rows (sys-host CONTRACTS 4.9, `shared/sdk/nx_sdk_row.h`) against the names
the user's own dump exports, and writes what the game code build needs to call the library instead of the lifted SDK
code. Design: research sdk-hle-design-20261119 sections 2.1-2.6. C only (no Python): it runs on a player's machine,
inside gamebuild, and in a Makefile port through `mk/sdkbind.mk` (guest-lifter CONTRACTS r18).

```
sdkbind --profile <guestlifter.profile> --out <dir> [--dump <dir> | --exefs <dir>] [--sdk-bind off|auto|<families>] [--deny <families>] [--keep]
```

- Modules: the profile's `modules` under `<dump>/<exefs>/` (default: `exefs` relative to the profile's folder); `--exefs <dir>` names the module folder itself (gamebuild passes the folder it reads, whatever the lifter profile's `exefs` says). A module
  the dump lacks is skipped. Read: NSO segments (LZ4), MOD0, the dynamic symbols (DT_HASH or DT_GNU_HASH), the build id
  and the sdk version string (report only).
- Selection: `sdk_bind` / `sdk_bind_deny` from the profile (`--sdk-bind` / `--deny` override them). `off`: nothing is
  bound and `thunks.c` has no plan. `auto`: every family; a list names families (`os` names `os.mutex` too).
- Tiers (design 2.1): L0 binds on the name. L1 also needs its family's closure: every exported function whose mangled
  name contains the family's type fragment must have a row (unless the family is `NX_SDK_F_PARTIAL_OK`). L2 also needs
  its layout variant confirmed for this sdk build: each present row's `variants` string (`<variant>:<build id>,...`,
  verified build-id lists are committed) must list the build id of the module it is in; otherwise
  the family is refused with the build id named. Blocking rows (`B`) get a plain thunk: they wait only inside the
  kernel's SVC entry (sys-host `SyshostSync`, filled by core/rt/bridge), which has the unwind points and the core
  gate re-entry. In a dual build, L2 rows never run in the mode-F harness (shared state). Rows that need stack
  arguments are refused. A refused family is not an error: it stays lifted.
- Libraries: `tables.c` lists every library sdkbind reads: sys-host (nn::util ...) and audio-host (nn::codec Opus, its CONTRACTS 8); the others join with their own
  accessor).

Outputs in `--out` (`sdkbind.local/` in a build folder). **All local: names and addresses from the user's dump. Never
commit them** (`tools/deny-patterns/paths.txt` refuses `sdkbind.local/`):

| file | what |
|---|---|
| `hle-<module>.txt` | the bound names the module defines: a second `--hle` list for gen.py (mk `GUESTLIFTER_SDKBIND`) |
| `hle.txt` | every bound name |
| `thunks.c` | one thunk `hle_<symbol>(Cpu *)` per bound row (A64: x0-x7, v0-v7; the result in w0 / x0 / v0), and the plan `nxglue_sdk_plan` (name hash, sig hash, tier, variant, family per row, and the slots) that core/rt binds at load (core/rt CONTRACTS 9). With `--keep` (dual builds, gen.py `--hle-keep`) a thunk whose slot is skipped (`SDKBIND_SKIP`) runs `hle_<symbol>__lifted` |
| `prune.txt` | reserved for step S3 (nothing pruned) |
| `bind.tsv` | module, guest address, size, name, family, tier, slot, library |
| `report.txt` | per module: build id, sdk version, exported functions; per family: bound (rows, guest bytes no longer lifted) or refused / absent with the reason; rows not bound and why |

Mode F (design 3.1), dual builds only: with `--keep`, `thunks.c` also carries the differential harness
(`sdkdiff_rt.c`, embedded at build time). At run time `NXGLUE_DEBUG_TEST=sdkdiff=<families|all>` (core/rt CONTRACTS 9;
`_SDKDIFF_EVERY=<n>` samples every nth call, `_SDKDIFF_FUZZ=<n>`: the first compared call of any row runs n synthetic inputs through every row that has a generator, so rows the game never calls are compared too)
makes each listed thunk run the row on a shadow of guest memory, then the lifted twin on the real memory; the game
keeps the twin's result and memory, and the result plus every byte the row wrote (and 16 bytes either side) are
compared. Log lines: `[sdkdiff] F mismatch <name>: ...` (16 per row, with the bytes around the first difference), `[sdkdiff] F
synthetic <name>: N input(s), M mismatch(es), U not comparable`, `[sdkdiff] F summary <name>: ...` at each power of two from 64 and at exit, `[sdkdiff] F total: ...` at
exit. Limits: writes the lifted twin makes away from the row's writes (more than 16 bytes off) are not seen; ranges the row
touches that overlap are merged into one shadow range; a call counts as "not comparable" only when the shadow runs out
(over 16384 ranges, or one merged range over 1 MiB). Synthetic inputs need guest addresses
to be host addresses (the x86 and arm64 builds); their generators are hand-written per row (util rows; zlib rows: streams from a small deflate writer of our own, damaged on purpose).

Exit: 0 (refused families included), 2 usage, 3 input problem (profile, module, arch = a32 with sdk_bind on), 5 output.

Tests: `make test` (`tests/test_sdkbind.sh`): fixture NSOs of our own (`tests/mkfix.py`), a fake two-library table
(`tests/fake_tables.c`: closure, tiers, blocking rows, selection, deny, GNU hash, LZ4), and sys-host's real util rows
called through the generated thunks (`tests/harness.c`, player and dual build).
