#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/check-old-names_selftest.sh: tools/check-old-names.sh passes a clean tree, fails each old spelling in a file body and
# in a file name, passes an old name only inside CHANGELOG with --changelog-ok, and treats bare nvn / hos as clean.
D=$(cd "$(dirname "$0")" && pwd); C="$D/check-old-names.sh"; T=$(mktemp -d "${TMPDIR:-/tmp}/oldnames.XXXXXX") || exit 2
trap 'rm -rf "$T"' EXIT; fails=0
a=nvn; b=hos; A=NVN
git init -q "$T" && cd "$T" || exit 2
git config user.email t@t; git config user.name t
echo 'gfxhost_create(); syshost_create(); [nvn] hos nvn_x hos_y Nxx Hxx N H' > clean.c; git add -A; git commit -qm c
expect() { want=$1; shift; git add -A >/dev/null 2>&1; sh "$C" "$@" >/dev/null 2>&1; rc=$?; [ $rc = $want ] || { echo "FAIL selftest: '$*' rc=$rc want $want ($LAST)"; fails=$((fails + 1)); }; }
LAST=clean; expect 0 .
for w in "${a}host_create" "${a}-host" "${A:-NVN}HOST_X" "N${a#n}host" "${b}host.h" "${b}-host" "$(echo $b | tr a-z A-Z)HOST_X" "H${b#h}host" "${b}_host"; do
  echo "x $w y" > bad.c; LAST="body $w"; expect 1 .; rm -f bad.c; done
u=_DIR; for w in "GFXHOST$u" "SYSHOST$u" "INPUTHOST$u" "GUESTLIFTER$u"; do echo "x \$($w)/include" > bad.mk; LAST="dirvar $w"; expect 1 .; rm -f bad.mk; done
echo "INPUTHOST${u}_COUNT GUESTLIFTER${u}TY_OK" > ok.c; LAST="dirvar lookalike"; expect 0 .; rm -f ok.c
x=nxglue; echo "Exec=${x}-a32 --port p" > bad.desktop; LAST=a32-exe; expect 1 .; rm -f bad.desktop
s=stage; e=_EXE; for w in "make por""t P=demo" "make pkg-$s PKG_EXE=x" "${x}-pkg-$s:" "NXGLUE_PORT$e := X" "make ${x}-launcher TARGET=board"; do
  echo "$w" > bad.sh; LAST="standalone $w"; expect 1 .; rm -f bad.sh; done
echo "make app-$s APP_STAGE=x; make unit-$s PKG_UNIT=c; ${x}-launcher-gen" > ok.sh; LAST="standalone lookalikes"; expect 0 .; rm -f ok.sh
mkdir -p ports/demo; echo "include x" > ports/demo/Makefile; LAST="port Makefile"; expect 1 .; rm -rf ports
echo "x" > "inc_${a}host.h"; LAST=filename; expect 1 .; rm -f "inc_${a}host.h"
echo "history: ${a}-host renamed" > CHANGELOG.md; LAST=changelog-strict; expect 1 .; LAST=changelog-ok; expect 0 --changelog-ok .
rm -f CHANGELOG.md; echo "see ${a}host" > sub_CHANGELOG.txt; LAST=nonmd; expect 1 --changelog-ok .
[ $fails = 0 ] && { echo "check-old-names selftest: ok"; exit 0; } || exit 1
