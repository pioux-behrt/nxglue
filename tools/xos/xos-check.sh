#!/bin/bash
# tools/xos/xos-check.sh: the cross-OS compile ratchet (G0 rows xos-win / xos-and, plan windows-android 5.4).
# SPDX-License-Identifier: MIT
#   tools/xos/xos-check.sh [--target <zig target>] [--baseline <file>] [--base <old baseline>] [--keep]
#   (make xos-win = --target x86_64-windows-gnu --baseline tools/xos/xos-win.baseline; make xos-and = --target
#   aarch64-linux-android.30 --baseline tools/xos/xos-and.baseline)
# What: every first-party library source that `make` compiles into the library archives (core, core/rt, sys-host,
# input-host, audio-host, gfx-host) is compiled for the target with the tree's own toolchain (shared/toolchain.mk:
# zig cc -target <t>, NXGLUE_ZTARGET), in a scratch B (build/xos-<t>); nothing runs on the target.
#   1. `make -n -B -w` with that B lists every compile (source -> object) the archives need for the target.
#   2. `make -k` builds them; a source whose object is missing afterwards failed (its own error, or a generated input
#      it needs failed: either way it does not build for the target yet).
#   3. The baseline file lists the sources (repo-relative, one per line, # comments) allowed to fail. It may only
#      shrink: a failing source not in it = FAIL; a listed source that now builds = FAIL ("remove it from the
#      baseline"); with --base <old>, a line not in the old baseline = FAIL ("baseline grew").
#   4. The archives in XOS_ARCHIVES (default for windows and android: core, core/rt, sys-host, input-host, audio-host) must exist.
# Inputs: SDL3_PREFIX / DEPS (headers only; default ~/nxglue-deps/x86_64), the zig of shared/toolchain.mk.
# Output: one line "xos-<os>: PASS|FAIL ..." (last line), per-source lines "XOS-FAIL <src>" / "XOS-FIXED <src>" /
# "XOS-GREW <src>" / "XOS-NOARCHIVE <a>" before it; the build log stays in <B>/xos.log. Exit 0 PASS, 1 FAIL, 2 usage.
set -u
T=x86_64-windows-gnu; BL=; BASE=; KEEP=0
while [ $# -gt 0 ]; do case "$1" in
  --target) T=$2; shift 2;; --baseline) BL=$2; shift 2;; --base) BASE=$2; shift 2;; --keep) KEEP=1; shift;;
  *) echo "usage: xos-check.sh [--target t] [--baseline f] [--base old] [--keep]"; exit 2;; esac; done
top=$(git rev-parse --show-toplevel 2>/dev/null) || { echo "xos-check: run inside the nxglue tree"; exit 2; }
cd "$top" || exit 2
case "$T" in *-windows-*) os=win;; *-android*) os=and;; *-macos*) os=mac;; *) os=${T%%-*};; esac
X=${DEPS:-${SDL3_PREFIX:-$HOME/nxglue-deps/x86_64}}
B=build/xos-$T
DIRS=${XOS_DIRS:-core core/rt modules/sys-host modules/input-host modules/audio-host modules/gfx-host}
case $os in win|and) defa="core/build/xos-$T/libnxglue.a core/rt/build/xos-$T/libnxglue_rt.a modules/sys-host/build/xos-$T/libsyshost.a modules/input-host/build/xos-$T/libinputhost.a modules/audio-host/build/xos-$T/libaudiohost.a";;
  *) defa=;; esac
ARCH_LIST=${XOS_ARCHIVES-$defa}
MK=(make NXGLUE_ZTARGET="$T" B="$B" DEPS="$X" SDL3_PREFIX="$X")
work=$(mktemp -d "${TMPDIR:-/tmp}/xos.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
for d in $DIRS; do rm -rf "$d/$B"; done
# 1. the compile list: "<repo-relative source>\t<object path relative to the repo>"
for d in $DIRS; do
  "${MK[@]}" -C "$d" -n -B -w all 2>/dev/null | awk -v top="$top" -v t="$T" '
    /Entering directory/ { s = $0; sub(/^[^`'\'']*[`'\'']/, "", s); sub(/'\''$/, "", s); dir[++n] = s; next }
    /Leaving directory/  { n--; next }
    index($0, "-target " t) && / -c / && /zig-cc/ {
      m = split($0, w, /[ \t]+/); o = ""; src = ""
      for (i = 1; i <= m; i++) {
        if (w[i] == "-o") { o = w[i + 1]; i++; continue }
        if (w[i] ~ /^-(include|MF|MT|MQ|I|isystem|iquote|x)$/) { i++; continue }
        if (w[i] ~ /^[^-].*\.(c|cc|cpp|cxx|S|s|m)$/) src = w[i]
      }
      if (o == "" || src == "" || o == "/dev/null") next
      cwd = dir[n]
      if (src !~ /^\//) src = cwd "/" src
      if (o !~ /^\//) o = cwd "/" o
      sub("^" top "/", "", src); sub("^" top "/", "", o)
      print src "\t" o }'
done | sort -u > "$work/list"
n=$(wc -l < "$work/list")
[ "$n" -gt 0 ] || { echo "xos-$os: FAIL no compile commands found for $T (toolchain or make -n problem)"; exit 1; }
# 2. the build (-k: every object it can)
L=$top/$B.log; mkdir -p "$(dirname "$L")"; : > "$L"
for d in $DIRS; do echo "== $d" >> "$L"; "${MK[@]}" --no-print-directory -C "$d" -k -j"${XOS_JOBS:-4}" all >> "$L" 2>&1; done
# 3. sources whose object is missing
awk -F'\t' '{ print $1 "\t" $2 }' "$work/list" | while IFS=$'\t' read -r s o; do [ -s "$o" ] || echo "$s"; done | sort -u > "$work/fail"
bl() { [ -n "$1" ] && [ -f "$1" ] && sed 's/#.*//; s/[[:space:]]*$//' "$1" | grep -v '^$' | sort -u; }
bl "$BL" > "$work/bl"; bl "$BASE" > "$work/base"
comm -23 "$work/fail" "$work/bl" > "$work/new"
cut -f1 "$work/list" | sort -u > "$work/all"
comm -12 "$work/bl" "$work/all" | comm -23 - "$work/fail" > "$work/fixed"
comm -23 "$work/bl" "$work/all" > "$work/gone"            # listed but no longer compiled at all (moved / deleted)
cat "$work/gone" >> "$work/fixed"
: > "$work/grew"; [ -n "$BASE" ] && comm -23 "$work/bl" "$work/base" > "$work/grew"
: > "$work/noarch"; for a in $ARCH_LIST; do [ -s "$a" ] || echo "$a" >> "$work/noarch"; done
sed 's/^/XOS-FAIL /' "$work/new"; sed 's/^/XOS-FIXED /' "$work/fixed"; sed 's/^/XOS-GREW /' "$work/grew"; sed 's/^/XOS-NOARCHIVE /' "$work/noarch"
c() { wc -l < "$1" | tr -d ' '; }
v=PASS; [ "$(c "$work/new")" = 0 ] && [ "$(c "$work/fixed")" = 0 ] && [ "$(c "$work/grew")" = 0 ] && [ "$(c "$work/noarch")" = 0 ] || v=FAIL
[ $KEEP = 1 ] || for d in $DIRS; do rm -rf "$d/$B"; done
echo "xos-$os: $v target=$T sources=$n failing=$(c "$work/fail") baseline=$(c "$work/bl") new_failures=$(c "$work/new") fixed_still_listed=$(c "$work/fixed") baseline_grew=$(c "$work/grew") missing_archives=$(c "$work/noarch") log=$B.log"
[ $v = PASS ]
