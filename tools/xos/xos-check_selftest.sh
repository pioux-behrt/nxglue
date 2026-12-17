#!/bin/bash
# tools/xos/xos-check_selftest.sh: the ratchet rules of tools/xos/xos-check.sh on a fake tree (make check row xos-selftest).
# No compiler: a fake "zig-cc" makes an object unless the source says BAD. SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")" && pwd); chk=$here/xos-check.sh
t=$(mktemp -d "${TMPDIR:-/tmp}/xos-selftest.XXXXXX") || exit 1
trap 'rm -rf "$t"' EXIT
fails=0
mkdir -p "$t/lib"
cat > "$t/lib/zig-cc" <<'EOF'
#!/bin/sh
# fake compiler: -c <src> -o <obj>; fails on a source holding BAD
o=; s=; while [ $# -gt 0 ]; do case "$1" in -o) o=$2; shift;; *.c) s=$1;; esac; shift; done
grep -q BAD "$s" && { echo "$s:1:1: error: bad"; exit 1; }
mkdir -p "$(dirname "$o")" && : > "$o" && echo obj > "$o"
EOF
chmod +x "$t/lib/zig-cc"
cat > "$t/lib/Makefile" <<'EOF'
B ?= build
SRCS := good.c bad.c also.c
all: $(B)/libfake.a
$(B)/libfake.a: $(patsubst %.c,$(B)/%.o,$(SRCS))
	cat $^ > $@
$(B)/%.o: %.c
	./zig-cc -target $(NXGLUE_ZTARGET) -c $< -o $@
EOF
echo 'int good;' > "$t/lib/good.c"; echo 'int bad; BAD' > "$t/lib/bad.c"; echo 'int also;' > "$t/lib/also.c"
( cd "$t" && git init -q && git add -A && git -c user.email=t@t -c user.name=t commit -qm t ) || exit 1
run() { ( cd "$t" && XOS_DIRS=lib XOS_ARCHIVES="${ARC-}" bash "$chk" --target x86_64-windows-gnu "$@" ) > "$t/out" 2>&1; echo $?; }
expect() { # expect <name> <rc> <grep in output> -- args
  local n=$1 want=$2 pat=$3; shift 4; local rc; rc=$(run "$@")
  if [ "$rc" = "$want" ] && grep -q -- "$pat" "$t/out"; then echo "ok   $n"
  else echo "FAIL $n: rc=$rc (want $want), no '$pat' in:"; sed 's/^/     /' "$t/out" | tail -8; fails=$((fails + 1)); fi; }
printf 'lib/bad.c\n' > "$t/bl.ok"; : > "$t/bl.empty"; printf '# old\nlib/bad.c\nlib/also.c\n' > "$t/bl.fixed"
printf 'lib/bad.c  # GAP\n' > "$t/bl.comment"; printf 'lib/bad.c\nlib/gone.c\n' > "$t/bl.gone"
ARC=
expect listed-failure-passes   0 'xos-win: PASS.*failing=1 baseline=1'        -- --baseline "$t/bl.ok"
expect comment-in-baseline     0 'xos-win: PASS'                              -- --baseline "$t/bl.comment"
expect unlisted-failure-fails  1 'XOS-FAIL lib/bad.c'                         -- --baseline "$t/bl.empty"
expect fixed-still-listed      1 'XOS-FIXED lib/also.c'                       -- --baseline "$t/bl.fixed"
expect gone-still-listed       1 'XOS-FIXED lib/gone.c'                       -- --baseline "$t/bl.gone"
expect baseline-grew           1 'XOS-GREW lib/bad.c'                         -- --baseline "$t/bl.ok" --base "$t/bl.empty"
expect baseline-shrank-ok      0 'baseline_grew=0'                            -- --baseline "$t/bl.ok" --base "$t/bl.fixed"
ARC=lib/build/xos-x86_64-windows-gnu/libfake.a   # (bad.c fails: the archive is not made)
expect missing-archive         1 'XOS-NOARCHIVE lib/build/xos-x86_64-windows-gnu/libfake.a' -- --baseline "$t/bl.ok"
ARC=
[ -e "$t/lib/build/xos-x86_64-windows-gnu" ] && { echo "FAIL scratch B left behind without --keep"; fails=$((fails + 1)); } || echo "ok   scratch-removed"
[ $fails = 0 ] && echo "xos-check selftest: ok" || echo "xos-check selftest: $fails failed"
[ $fails = 0 ]
