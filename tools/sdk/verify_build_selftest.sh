#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/sdk/verify_build_selftest.sh: sdk-guard (verify_build.py) on fake trees, no build: a port outside any checkout, a monorepo
# port folder <checkout>/ports/<code> (owner 12-08 ports-in-monorepo), and what must still fail (a checkout path outside the port
# folder, another port, a tree elsewhere in a checkout), and guard layer 1 (nxglue-sdk.mk) for a bundle in build/sdk/ of a checkout. Exit 1 on failure.
ulimit -v 2097152   # memory backstop for the python under test (owner 12-04)
here=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d "${TMPDIR:-/tmp}/sdkguard.XXXXXX"); trap 'rm -rf "$T"' EXIT; bad=0
G() { out=$(python3 "$here/verify_build.py" "$1" --sdk "$T/sdk" --tree "$2" 2>&1); rc=$?; }
ck() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1: rc=$rc $out"; bad=1; fi; }
mkdir -p "$T/sdk/include" && echo '{}' > "$T/sdk/SDK.json" && echo 'int x;' > "$T/sdk/include/x.h"
C=$T/mono; mkdir -p "$C/.git" "$C/modules/gfx-host" "$C/core/rt" "$C/ports/p/runtime" "$C/ports/q" "$C/other/p/runtime"; echo 'int y;' > "$C/core/rt/y.h"; echo 'int b;' > "$C/ports/q/b.h"
# dep <port tree> <extra dep>: a build dir under the tree whose a.d names the port source, the bundle header and <extra>
dep() { mkdir -p "$1/build/t" "$1/runtime"; echo 'int a;' > "$1/runtime/a.c"; printf 'build/t/a.o: runtime/a.c %s %s\n' "$T/sdk/include/x.h" "${2:-}" > "$1/build/t/a.d"; }
O=$T/outside/p; dep "$O"; G "$O/build/t" "$O"; ck "port outside any checkout: ok" '[ $rc = 0 ] && grep -q "sdk-guard: ok" <<<"$out"'
dep "$C/ports/p"; G "$C/ports/p/build/t" "$C/ports/p"; ck "monorepo port folder ports/<code>: ok" '[ $rc = 0 ] && grep -q "sdk-guard: ok" <<<"$out"'
dep "$C/ports/p" "$C/core/rt/y.h"; G "$C/ports/p/build/t" "$C/ports/p"; ck "monorepo port reaching core/: FAIL (monorepo checkout)" '[ $rc = 1 ] && grep -q "core/rt/y.h.*monorepo checkout" <<<"$out"'
dep "$C/ports/p" "../q/b.h"; G "$C/ports/p/build/t" "$C/ports/p"; ck "monorepo port reaching another port: FAIL" '[ $rc = 1 ] && grep -q "ports/q/b.h" <<<"$out"'
dep "$C/other/p"; G "$C/other/p/build/t" "$C/other/p"; ck "a tree elsewhere in a checkout: FAIL" '[ $rc = 1 ] && grep -q "inside a monorepo checkout" <<<"$out"'
dep "$C/ports/p"; mkdir -p "$C/ports/p/sub"; G "$C/ports/p/build/t" "$C/ports/p/sub"; ck "a sub folder of a port folder is not a port tree: FAIL" '[ $rc = 1 ] && grep -q "inside a monorepo checkout" <<<"$out"'
# the app link (tools/ports/app.sh): the first unit's link.d names the other units' objects in their own build dirs; --also allows them
U=$C/build/app/units; mkdir -p "$U/p" "$U/q" && : > "$U/q/q.o" && printf '%s/nxglue: %s/q/q.o\n' "$U/p" "$U" > "$U/p/link.d"
out=$(python3 "$here/verify_build.py" "$U/p" --sdk "$T/sdk" --tree "$C/ports/p" 2>&1); rc=$?; ck "app link without --also: another unit's object FAILs" '[ $rc = 1 ] && grep -q "units/q/q.o" <<<"$out"'
out=$(python3 "$here/verify_build.py" "$U/p" --sdk "$T/sdk" --tree "$C/ports/p" --also "$U" 2>&1); rc=$?; ck "app link with --also <units>: ok" '[ $rc = 0 ] && grep -q "sdk-guard: ok" <<<"$out"'
printf '%s/nxglue: %s/core/rt/y.h\n' "$U/p" "$C" > "$U/p/link.d"; out=$(python3 "$here/verify_build.py" "$U/p" --sdk "$T/sdk" --tree "$C/ports/p" --also "$U" 2>&1); rc=$?; ck "--also does not open the checkout: core/ still FAILs" '[ $rc = 1 ] && grep -q "core/rt/y.h" <<<"$out"'
# guard layer 1 (nxglue-sdk.mk, make time): a bundle inside a git work tree is refused, but the ignored build/sdk/ of a monorepo checkout
L1() { out=$(cd "$T" && make -f "$here/nxglue-sdk.mk" NXGLUE_SDK="$1" sdk-guard-l1-probe 2>&1); }
mkb() { mkdir -p "$1/mk"; echo '{}' > "$1/SDK.json"; : > "$1/mk/sdk-vars.mk"; }
R=$T/repo; mkdir -p "$R/modules/gfx-host" && git -C "$R" init -q . && printf 'build/\n' > "$R/.gitignore"
mkb "$R/build/sdk/x86_64-linux"; L1 "$R/build/sdk/x86_64-linux"; rc=-; ck "layer 1: a monorepo checkout's ignored build/sdk/ bundle passes" '! grep -q "inside a git work tree" <<<"$out"'
mkb "$R/other/sdk"; L1 "$R/other/sdk"; ck "layer 1: a bundle elsewhere in the checkout fails" 'grep -q "inside a git work tree" <<<"$out"'
printf '' > "$R/.gitignore"; L1 "$R/build/sdk/x86_64-linux"; ck "layer 1: build/sdk/ not ignored fails" 'grep -q "inside a git work tree" <<<"$out"'
P=$T/plain; mkdir -p "$P" && git -C "$P" init -q . && printf 'build/\n' > "$P/.gitignore"; mkb "$P/build/sdk/x"; L1 "$P/build/sdk/x"; ck "layer 1: build/sdk/ of a checkout that is not the monorepo fails" 'grep -q "inside a git work tree" <<<"$out"'
mkb "$T/store/b"; L1 "$T/store/b"; ck "layer 1: a bundle outside any work tree passes" '! grep -q "inside a git work tree" <<<"$out"'
[ $bad = 0 ] && echo "sdk-guard selftest: all ok" || { echo "sdk-guard selftest: FAILED"; exit 1; }
