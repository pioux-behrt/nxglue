#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/check-env-names_selftest.sh: check-env-names.sh passes a clean tree and fails a planted other spelling of an
# NXGLUE_<X> setting (module name, port prefix, placeholder) or of a developer list entry (S2L F1b), a menu row outside
# NXGLUE_, and an ops tree's port or developer name.
C=$(cd "$(dirname "$0")" && pwd)/check-env-names.sh
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; bad=0
mk() {   # mk <dir>: a minimal library tree
    d=$1; rm -rf "$d"; mkdir -p "$d/modules/gfx-host/src/settings" "$d/modules/sys-host/src/settings" "$d/modules/input-host/src/settings" \
        "$d/modules/audio-host/src/settings" "$d/tools" "$d/ports/demo"
    printf 'NXGLUE_FOO\t-\t0\tbool\t1\t0\t-\tplayer\tfoo\tdisplay:1\tlive\tFoo\t-\td\t-\t-\t-\nGFXHOST_DEV\t-\t0\tbool\t0\t0\t-\t-\t-\t-\t-\t-\t-\td\t-\t-\t-\n' > "$d/modules/gfx-host/src/settings/settings.tsv"
    printf 'NXGLUE_VOLUME\t-\t0\tint\t1\t100\t-\tplayer\tvolume\t-\t-\t-\t-\td\t-\t-\t-\n' > "$d/modules/sys-host/src/settings/settings.tsv"
    printf 'bar\tNXGLUE_BAR\t0\tint\t1\t1\t-\tplayer\tbar\t-\t-\t-\t-\td\t-\t-\t-\n' > "$d/modules/input-host/src/settings/settings.tsv"
    printf 'AUDIOHOST_LOG\t-\t0\tbool\t0\t0\t-\t-\t-\t-\t-\t-\t-\td\t-\t-\t-\n' > "$d/modules/audio-host/src/settings/settings.tsv"
    printf 'NXGLUE_DEBUG_FEATURE:zzdbg\t-\t0\tbool\t0\t-\t-\t-\t-\t-\t-\t-\t-\td\t-\t-\t-\n' >> "$d/modules/gfx-host/src/settings/settings.tsv"
    mkdir -p "$d/shared/debug"; printf 'NXGLUE_DEBUG_TEST:zzgate\tcore/rt\tx\nNXGLUE_DEBUG_TEST:zztool.cache\ttool:zztool\tx\n' > "$d/shared/debug/ids.tsv"
    printf 'NXGLUE_DATA_ROOT\tx\ty\n' > "$d/tools/env-launcher.tsv"
    printf '[port]\nprefix = DEMO\n' > "$d/ports/demo/nxglue.profile"
    printf 'getenv("NXGLUE_FOO"); getenv("GFXHOST_DEV"); NXGLUE_DATA_ROOT\n' > "$d/a.c"
    (cd "$d" && git init -q && git add -A && git -c user.name=t -c user.email=t@t commit -qm t)
}
expect() {   # expect <rc> <what> <args...>
    want=$1 what=$2; shift 2
    sh "$C" "$@" >/dev/null 2>&1; rc=$?
    [ $rc = "$want" ] || { echo "FAIL: $what (rc $rc, want $want)"; bad=1; }
}
mk "$T/lib"; expect 0 "clean tree passes" "$T/lib"
for s in 'GFXHOST_FOO' 'DEMO_FOO' 'DEMO_VK_FOO' '<P>_BAR' 'INPUTHOST_BAR' 'DEMO_DATA_ROOT' '<PREFIX>''_DATA_ROOT' \
         'GFXHOST_ZZDBG' 'GFXHOST_NO_ZZDBG' 'DEMO_ZZGATE' 'SYSHOST_ZZGATE' 'ZZTOOL_CACHE'; do
    mk "$T/lib"; echo "x $s y" > "$T/lib/b.md"; (cd "$T/lib" && git add -A && git -c user.name=t -c user.email=t@t commit -qm b)
    expect 1 "planted $s fails" "$T/lib"
done
mk "$T/lib"; echo "GFXHOST_FOO (history)" > "$T/lib/CHANGELOG.md"; (cd "$T/lib" && git add -A && git -c user.name=t -c user.email=t@t commit -qm c)
expect 0 "a CHANGELOG history line passes" "$T/lib"
mk "$T/lib"; echo 'NXGLUE_DEBUG_FEATURE=-zzdbg NXGLUE_DEBUG_TEST=zzgate=0,zztool.cache=x' > "$T/lib/b.md"; (cd "$T/lib" && git add -A && git -c user.name=t -c user.email=t@t commit -qm e)
expect 0 "developer list entries pass" "$T/lib"
mk "$T/lib"; echo 'const char *k = "ZZGATE";' > "$T/lib/c.c"; (cd "$T/lib" && git add -A && git -c user.name=t -c user.email=t@t commit -qm f)
expect 1 "an old suffix lookup string fails" "$T/lib"
mk "$T/lib"; printf 'GFXHOST_NEWROW\t-\t0\tbool\t1\t0\t-\tplayer\tnewrow\tdisplay:3\tlive\tNew\t-\td\t-\t-\t-\n' >> "$T/lib/modules/gfx-host/src/settings/settings.tsv"
(cd "$T/lib" && git add -A && git -c user.name=t -c user.email=t@t commit -qm d); expect 1 "a menu row outside NXGLUE_ fails" "$T/lib"
mk "$T/lib"; mkdir -p "$T/ops"; (cd "$T/ops" && git init -q && echo 'export OLDPORT_FOO=1 BENCH_SAVE_DIR=x' > s.sh && git add -A && git -c user.name=t -c user.email=t@t commit -qm o)
expect 1 "an ops tree with an old port spelling fails" --names-from "$T/lib" "$T/ops"
(cd "$T/ops" && echo 'export GFXHOST_NO_ZZDBG=1' > s.sh && git add -A && git -c user.name=t -c user.email=t@t commit -qm o1)
expect 1 "an ops tree with an old developer spelling fails" --names-from "$T/lib" "$T/ops"
(cd "$T/ops" && echo 'export NXGLUE_FOO=1 BENCH_SAVE_DIR=x' > s.sh && git add -A && git -c user.name=t -c user.email=t@t commit -qm o2)
expect 0 "a clean ops tree passes" --names-from "$T/lib" "$T/ops"
[ $bad = 0 ] && echo "check-env-names selftest: ok" || { echo "check-env-names selftest: FAILED"; exit 1; }
