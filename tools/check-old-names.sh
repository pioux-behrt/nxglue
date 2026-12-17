#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/check-old-names.sh [--changelog-ok] [<tree>]: no tracked file or file name uses a pre-rename library name
# (lib-rename S3, owner 12-07: the rename bridge is deleted and stays deleted). Seconds, no build. Exit 1 on any hit.
# The two old words are built from parts so that this file never matches its own rule. `nvn` / `hos` alone (the Switch
# APIs, the profile section [nvn]) are not old names. --changelog-ok: CHANGELOG*.md history lines may keep old names
# (the library repo only). A binary file is checked by `git grep -a` too (a font name table counts).
a=nvn; b=hos; A=NVN; B=HOS
cap() { f=$(printf %s "$1" | cut -c1 | tr a-z A-Z); r=$(printf %s "$1" | cut -c2-); printf "%s%s" "$f" "$r"; }
PAT="${a}host|${a}-host|${a}_host|${A}HOST|$(cap $a)host|${b}host|${b}-host|${b}_host|${B}HOST|$(cap $b)host"
# The launcher governor cut-over (owner 12-12): the game sets the CPU / GPU governors itself (sys-host
# syshost_plat_governors_start, NXGLUE_GOVERNOR); the launcher's names stay gone (built from parts, as above).
g=GOVERN; l=NXGLUE_LAUNCHER_
PAT="$PAT|L_CPU_${g}OR|${l}GPUGOV|${l}GOV([^A-Z_]|$)|fix_gpu_$(printf %s $g | tr A-Z a-z)or|--cpu-$(printf %s $g | tr A-Z a-z)or"
# The old per-library dir variables (owner 12-13, no bridges): a module is at $(NXGLUE_DIR)/modules/<m>. Built from parts.
u=_DIR; DIRPAT="GFXHOST${u}|SYSHOST${u}|INPUTHOST${u}([^_A-Z]|$)|GUESTLIFTER${u}([^_A-Z]|$)"
# One executable for A64 and A32 units (owner 12-13): the app's second, A32-only executable is gone, and so is its name.
x=nxglue; PAT="$PAT|${x}-a32"
# No standalone port build (owner 12-13): a port is a unit of the one app (make app PORTS=..., nxglue --port <code>); the per-port
# build target, package stage, launcher target and executable-name value are gone, and so is a port Makefile. Built from parts.
s=stage; e=_EXE; m="make por"; PAT="$PAT|${m}t P=|pkg-${s}|${x}-pkg-${s}|NXGLUE_PORT${e}|${x}-launcher([^-a-z]|$)"
ok=0; [ "${1:-}" = --changelog-ok ] && { ok=1; shift; }
tree=${1:-.}
cd "$tree" || { echo "FAIL old-names: no tree $tree"; exit 2; }
git rev-parse --show-toplevel >/dev/null 2>&1 || { echo "FAIL old-names: $tree is not a git tree"; exit 2; }
ex=; [ $ok = 1 ] && ex=':!*CHANGELOG*.md'
# shellcheck disable=SC2086
hits=$(git grep -naE "$PAT" -- . $ex 2>/dev/null | cut -c1-160)
dh=$(git grep -naE "$DIRPAT" -- . ":!*CHANGES.md" ":!*CHANGELOG*.md" ":!tools/sdk/nxglue-sdk.mk" ":!tools/sdk/test_sdk.sh" 2>/dev/null | cut -c1-160)
[ -n "$dh" ] && hits=$(printf "%s\n%s" "$hits" "$dh")
names=$(git ls-files -- . $ex | grep -E "$PAT|^ports/[^/]+/(Makefile|GNUmakefile|makefile|.*\.mk)$")
n=0
[ -n "$hits" ] && { n=$((n + $(printf '%s\n' "$hits" | grep -c .))); printf '%s\n' "$hits" | head -30 | sed 's/^/  /'; }
[ -n "$names" ] && { n=$((n + $(printf '%s\n' "$names" | grep -c .))); printf '%s\n' "$names" | head -10 | sed 's/^/  file name: /'; }
if [ $n = 0 ]; then echo "old-names: ok (0 hits)"; exit 0; fi
echo "FAIL old-names: $n hit(s): a pre-rename library name (gfx-host / sys-host are the names: gfxhost_*, GFXHOST_*, syshost_*, SYSHOST_*, nxglue_gfxhost.h; the governors: syshost_plat_governors_start, NXGLUE_GOVERNOR; no standalone port build: make app PORTS=, nxglue --port, unit-stage; one app executable: nxglue for A64 and A32 units); no alias exists, switch the file to the new name"
exit 1
