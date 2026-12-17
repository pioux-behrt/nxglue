#!/bin/sh
# tests/t0/record.sh: record the T0 vectors on real AArch64 CPUs (docs/oracle.md "T0"; gate G3). SPDX-License-Identifier: MIT
#   sh tests/t0/record.sh build DIR [N] [SEED]   DIR/t0native (static aarch64), DIR/cases.txt (t0gen cases N SEED)
#   (on each board: ./t0native cases.txt > vec-<board>.txt; the fleet side is local, e.g. through `b <board>`)
#   sh tests/t0/record.sh merge OUT VEC_A VEC_B [LABEL]   OUT = the vectors both CPUs agree on, with the header
# A case one CPU drops (SIGILL: a feature only the other has; a fault) or that two CPUs run differently (CONSTRAINED
# UNPREDICTABLE forms, implementation-defined results) is left out and counted. The cases are synthetic (t0gen):
# no game code or data is ever recorded.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
case ${1:-} in
build)
    D=$2; N=${3:-60}; SEED=${4:-7e57b10c}; mkdir -p "$D"
    cc -O1 -o "$D/t0gen" "$HERE/t0gen.c"
    "$D/t0gen" cases "$N" "$SEED" > "$D/cases.txt"
    clang --target=aarch64-linux-gnu -mcpu=generic -static -fuse-ld=lld -O1 -I"$HERE" -o "$D/t0native" "$HERE/t0native.c"
    echo "record: $D/t0native, $(grep -vc '^#' "$D/cases.txt") cases" ;;
merge)
    OUT=$2 A=$3 B=$4 LABEL=${5:-"$(basename "$3") + $(basename "$4")"}
    T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
    grep -v '^#' "$A" | sort > "$T/a"; grep -v '^#' "$B" | sort > "$T/b"
    comm -12 "$T/a" "$T/b" > "$T/both"
    cut -d' ' -f1 "$T/a" | sort > "$T/na"; cut -d' ' -f1 "$T/b" | sort > "$T/nb"
    comm -12 "$T/na" "$T/nb" > "$T/nboth"
    dis=$(( $(wc -l < "$T/nboth") - $(wc -l < "$T/both") ))
    { echo "# T0 vectors: synthetic blocks from tests/t0/t0gen.c ($(head -1 "$A" | sed 's/^# T0 cases: //; s/^# //')),"
      echo "# run natively on $LABEL; kept where both CPUs agree. No game code or data. Regenerate: tests/t0/record.sh."
      sort -t_ -k1,2 -k3,3n "$T/both"; } > "$OUT"
    echo "merge: $(wc -l < "$T/both") agreed, $dis disagree, $(comm -23 "$T/na" "$T/nb" | wc -l) only in $(basename "$A"), $(comm -13 "$T/na" "$T/nb" | wc -l) only in $(basename "$B")"
    comm -12 "$T/na" "$T/nb" | join - "$T/a" | sort > "$T/ja"
    comm -12 "$T/na" "$T/nb" | join - "$T/b" | sort > "$T/jb"
    diff "$T/ja" "$T/jb" | grep '^<' | cut -d' ' -f2 | head -20 | sed 's/^/merge: disagree /' || true ;;
*) echo "usage: record.sh build DIR [N] [SEED] | merge OUT VEC_A VEC_B [LABEL]"; exit 2 ;;
esac
