# Rolling save backups (syshost_savebak.h)

Version `SYSHOST_SAVEBAK_VERSION 1`; not part of `SYSHOST_ABI`. File operations only (no instance, no Horizon calls).

## What a port does
1. At the save mount (the port's OpenSaveDataFileSystem answer) open one handle per mounted save folder:
   `SyshostSaveBakConfig c = {.size = sizeof c, .save_dir = <folder>, .keep = syshost_savebak_keep_setting(inst)};`
   then `syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_BOOT)` (the state the game starts from).
2. On the game's IFileSystem Commit (cmd 10), and optionally on a save file's Flush: `syshost_savebak_snapshot(b, SYSHOST_SAVEBAK_COMMIT)`.
3. A menu "Back up now" row (not in sys-host yet) calls it with `SYSHOST_SAVEBAK_NOW`. `syshost_savebak_close` at shutdown.

## What it does
- Copies the save folder to `<save folder>.backups/<UTC YYYYmmdd-HHMMSS>/` (a sibling; `backup_dir` overrides). A copy is made in
  `.tmp-<stamp>/` and renamed, so a copy is whole or absent; leftovers of a killed copy are deleted at the next open.
- Keeps the newest `keep` copies (setting `NXGLUE_SAVE_BACKUPS`, ini `save_backups`, 0..10, default 3; 0 = off, nothing created).
- A COMMIT snapshot is made at most every `min_interval_s` (default 120 s) and only when something changed (names, sizes and
  mtimes; copies keep mtimes, so an unchanged folder is told from its newest copy without reading it: a boot with an unchanged
  save makes no duplicate).
- Size cap `cap_bytes` (default 256 MiB for all copies): the oldest copies go first, the newest stays; a folder larger than the cap
  is not copied (FAILED, counted).
- Folders up to `sync_limit_bytes` (4 MiB) are copied on the calling thread (measured: see the report); bigger ones in one worker
  thread. The worker compares the folder's signature before and after; if the game wrote meanwhile the copy is thrown away
  (`stats.torn`) and the next COMMIT retries. `syshost_savebak_wait` / `_close` join it.
- Links are skipped; only regular files and folders are copied. fsync is off by default (`SYSHOST_SAVEBAK_F_FSYNC` turns it on).

## Restore (manual, documented step)
Quit the game. Pick a copy (`ls <save folder>.backups`, newest last by name; times are UTC). Move the current save folder aside
(`mv save_1 save_1.broken`), then `cp -a save_1.backups/<name> save_1`. Start the game. Nothing else reads or writes the backups.

## Ports
Every port today has its own fs service (`src/runtime/services/fs.c`, a host-directory IFileSystem; Commit is `case 10: break;`).
The same two calls go into that file until the nxglue fs service exists (then once, in nxglue). Credit: the idea of dated copies of
the save folder kept per boot is from nxrt `save/save.c` (Unlicense).
