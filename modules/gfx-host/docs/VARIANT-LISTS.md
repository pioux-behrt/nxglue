# Shipped shader variant lists (`shader_variants.txt`)

A port may ship a list of the shader variants its game builds, so the library builds them before the game needs them,
and a first visit anywhere has no shader compile hitch. This matters most on Mali and Turnip, where a pipeline compile
can take seconds. Owner approval: 12-02 (up-retri-variantlist). Owner m300: this is a library feature for every port,
and a port supplies only data.

## What a list holds

- Hash-only records. Each record is the pipeline or compute state in NVN terms (formats, vertex layout, blend, topology,
  sample count, local size) plus a 64-bit one-way hash (FNV-1a) of each shader's guest code bytes, up to the end of its
  constants (`shader_code_hash`, `shader_stage_hash`).
- No shader code, no disassembly and no names. The library finds the code by hash in the player's own game files (the
  index in `shader_prep.c`), or in the player's own code store (`cache/shader_code.bin`). The index reads the shader, effect
  and UI archives (`*.bfsha`, `*.ptcl`, `*.arc`, Yaz0 `*.szs` in shader and effect folders), also when they are zstd
  files (one frame, alone or behind its 4-byte decoded size: `*.zst`, `*.cmp`), and the main module's data; from
  compressed files it keeps only the listed records' code. The model archives (`*.bfres`, compressed or not) are
  searched last, only while a listed shader is still missing.
- The record text form is the one `NXGLUE_DEBUG_TEST=record_keys` writes and `cache/shader_seen.txt` uses:
  `G vs=<16 hex> fs=<16 hex> f= a= s= c= d= n= m= b= B= k= t= p=` and `C cs=<16 hex> l=x,y,z`.

## File

```
# gfxhost-variants 1           (first line: the record format version; another version = the list is not used)
# title 0100xxxxxxxxxxxx       (optional header lines: "# <key> <value>"; keys title, game, exe, lib, records, tour;
# exe <16 hex>                  values [0-9a-z.+-] only, so no free text and no names)
# lib 0.2.3-dev.709+g...
G vs=... fs=... ...
C cs=... l=64,1,1
```

- Where it is read from: `shader_variants.txt` in the executable's folder. This is the same rule as `nxglue.profile`, and
  the port's packaging puts it there. There is no setting, and the port has no code for it.
- `NXGLUE_DEBUG_TRACE=shader_list=<file>` (tests) still replaces it, and then the player's own list is not used.
- A list from the library's own build (`SHADER_SEED`) is still used when there is no file.
- The loader checks the whole file (`shader_variant_list_check`): the version line, then only records in their exact
  text form (each must give back the same bytes when it is parsed and formatted again), header lines or empty lines.
  It also has a size cap of 8 MiB. If any line fails, the whole list is not used, and the log gets one line naming
  that line. A list that passes is logged as `[shader] shipped list <path>: N records`.

## Behaviour

- **Install step (owner 12-11):** the setup's "Preparing graphics" step (core binder `nxglue_setup.h`, after the game code)
  builds every record into the pipeline cache with this box's driver, cpu_count - 1 threads, resumable, skippable
  (CONTRACTS §1.27 "The install step"). The list file lives next to the port's `nxglue.profile` (an app's unit folder).
- **At launch:** `NXGLUE_DEBUG_TEST=shader_prep` defaults to 2 for every port, so the background preparation starts at device
  creation (nice 19, two builds in flight) and works only when `cache/pipelines_prepared.txt` is not complete for this
  GPU and driver (a skipped install step, a new driver or GPU).
  1. It builds the shipped records first.
  2. Then it builds the player's own list (`cache/shader_seen.txt`), skipping records that are already shipped.
  3. Then the asset list, when `NXGLUE_DEBUG_TUNE=pipeline_prewarm=assets`.

  `NXGLUE_DEBUG_TEST=shader_prep=0` or `NXGLUE_DEBUG_TUNE=pipeline_prewarm=off` turns it off.
- **Without a list file:** the player's own list alone, after a new driver or GPU (no install step for a new player).
- **Records whose code is not found** in this player's game files (another game version, or an update) are skipped and
  counted as `not found`. A stale list costs only that.
- **Driver differences:** the records hold only NVN state. Each backend builds its own pipelines from the same record,
  through the same code its draws use (`renderer_prepare_ex`). The driver's pipeline cache and its tag (translator,
  GPU, driver) are separate, and a translator change only rebuilds that cache.
- **First visits:** anything the list misses still compiles at first use and is logged as
  `[shader] first visit N: <kind> <hash> [<hash>] frame=<f>`. The frame is used to split load-time and play-time builds.

## Recording a list (dev only)

`tools/variant_tour.sh -p <PREFIX> -w <points> -r <runner> -o <out> -d <work dir>`

- It runs the port's warp points (sys-host `syshost_warp`, `<PREFIX>_WARP`; primary warp method only).
- Each point (or group of up to 16) runs under `NXGLUE_DEBUG_TEST=record_keys`.
- It merges the runs (sorted union, and `-m` keeps an older list), writes the header from the run-ident line, and checks
  the result.
- The runner is the harness's own game launch (gamerun, scratch save, audio off).

## Checking (commit hook)

`tools/variant_list_check.sh <list>` applies the same rules as the loader, plus these:

- ASCII only;
- at most 200000 records;
- no zero hash.

`make precheck` runs its self-test. A port's commit hook runs it on its `shader_variants.txt`.
