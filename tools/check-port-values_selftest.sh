#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/check-port-values_selftest.sh: check-port-values.sh passes a clean tree and fails a planted environment
# spelling of a port value (GFXHOST_<X>=, export P_<X>=, setenv), SYSHOST_NFP, and a SYSHOST_MOVIE_<X> port fact;
# test files and an ops tree's own variables are judged as documented.
C=$(cd "$(dirname "$0")" && pwd)/check-port-values.sh
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; bad=0
commit() { (cd "$1" && git add -A && git -c user.name=t -c user.email=t@t commit -qm "$2"); }
mk() {   # mk <dir>: a minimal library tree
    d=$1; rm -rf "$d"; mkdir -p "$d/modules/gfx-host/src/settings" "$d/ports/demo"
    printf 'GFXHOST_PV\t-\t0\tint\t2\t0\t-\t-\t-\t-\t-\t-\t-\td\t-\t-\t-\nGFXHOST_DEV\t-\t0\tbool\t1\t0\t-\t-\t-\t-\t-\t-\t-\td\t-\t-\t-\n' > "$d/modules/gfx-host/src/settings/settings.tsv"
    printf '[port]\nprefix = DEMO\n[nvn]\nPV = 1\n[hos]\nMOVIE_EX_SLOT2 = path\n' > "$d/ports/demo/nxglue.profile"
    printf 'export GFXHOST_DEV=1\nread("GFXHOST_PV");\n' > "$d/a.sh"
    (cd "$d" && git init -q) && commit "$d" t
}
expect() {   # expect <rc> <what> <args...>
    want=$1 what=$2; shift 2
    sh "$C" "$@" >/dev/null 2>&1; rc=$?
    [ $rc = "$want" ] || { echo "FAIL: $what (rc $rc, want $want)"; bad=1; }
}
mk "$T/lib"; expect 0 "clean tree passes" "$T/lib"
for s in 'GFXHOST_PV=1 ./game' 'export DEMO_PV=1' 'x; env DEMO_VK_PV=2 run' 'SYSHOST_NFP' 'SYSHOST_MOVIE_EX_SLOT2=path'; do
    mk "$T/lib"; printf '%s\n' "$s" > "$T/lib/b.sh"; commit "$T/lib" b
    expect 1 "planted $s fails" "$T/lib"
done
mk "$T/lib"; printf 'setenv("GFXHOST_PV", "1", 1);\n' > "$T/lib/b.c"; commit "$T/lib" b; expect 1 "a setenv in C fails" "$T/lib"
mk "$T/lib"; printf '# GFXHOST_PV=1 turns it on\n' > "$T/lib/b.sh"; printf '// GFXHOST_PV=1: on\n' > "$T/lib/b.c"; commit "$T/lib" b
expect 0 "value notation in comments passes" "$T/lib"
mk "$T/lib"; mkdir -p "$T/lib/modules/gfx-host/tests"; echo 'GFXHOST_PV=1 ./t' > "$T/lib/modules/gfx-host/tests/x.sh"; commit "$T/lib" c
expect 0 "a test embedder passes" "$T/lib"
mkdir -p "$T/ops"; (cd "$T/ops" && git init -q && echo 'export OLDPORT_PV=1' > s.sh) && commit "$T/ops" o
expect 1 "an ops tree setting a port value fails" --names-from "$T/lib" "$T/ops"
echo 'export GFXHOST_DEV=1 BENCH_PVX=2' > "$T/ops/s.sh"; commit "$T/ops" o2
expect 0 "a clean ops tree passes" --names-from "$T/lib" "$T/ops"
[ $bad = 0 ] && echo "check-port-values selftest: ok" || { echo "check-port-values selftest: FAILED"; exit 1; }
