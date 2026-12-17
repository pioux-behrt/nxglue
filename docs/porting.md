# Porting notes: what a port changes to use the monorepo

1. Point `NXGLUE_DIR` at the monorepo checkout and include `$(NXGLUE_DIR)/mk/nxglue.mk` after setting `NXGLUE_USE`
   (for example `core binders gfx-host sys-host input-host guest-lifter`).
2. `mk/nxglue.mk` sets `NXGLUE_INC_*` and `NXGLUE_LIB_*` for each part in `NXGLUE_USE`; give one of those on the
   command line to override it.
3. A port that used the stage-1 nxglue renames `NXGLUE_ABI` to `NXGLUE_CORE_ABI` (and `_OLDEST`).
4. Builds through the build-slot wrapper list the one monorepo dir in their sync list.
5. A private copy of guest-lifter in a port goes away for `modules/guest-lifter`; port-specific lifter behaviour
   becomes a profile value.
6. Pin a pushed sha or tag; the pin is current while `git diff --quiet <pin> main -- $(NXGLUE_PIN_DIRS)` is empty.
