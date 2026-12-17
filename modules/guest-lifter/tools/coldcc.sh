#!/bin/sh
# coldcc.sh <src.c> <out.o> <cc> <flags...>: compile one generated file that holds cold-giant functions (optnone, noinline
# marks) at the normal opt level with LICM promotion off, capped: 6 GB virtual (COLDCC_MB), 600 s (COLDCC_S).
# On OOM, timeout or any failure it compiles the file as written (the optnone path). One line per file to $COLDCC_LOG
# (default build/coldcc.log): file, path (licm|optnone-fallback), seconds, peak RSS KB.
# mk/guestlifter.mk calls it for `coldmode = licm` (GUESTLIFTER_GEN_CC). Origin: MANIFEST.sha256. SPDX-License-Identifier: MIT
src=$1; out=$2; cc=$3; shift 3
log=${COLDCC_LOG:-/dev/null}; mb=${COLDCC_MB:-6144}; secs=${COLDCC_S:-600}
t0=$(date +%s); tm=$(mktemp)
if ( ulimit -v $((mb*1024)); sed "s/optnone, noinline/noinline/" "$src" | /usr/bin/time -f %M -o "$tm" timeout "$secs" $cc "$@" -mllvm -disable-licm-promotion -I"$(dirname "$src")" -x c - -c -o "$out" ) 2>/dev/null; then
  echo "$(basename "$src") licm $(( $(date +%s)-t0 ))s $(tail -1 "$tm")KB" >> "$log"
else
  pk=$(tail -1 "$tm" 2>/dev/null); rm -f "$out"
  t1=$(date +%s)
  /usr/bin/time -f %M -o "$tm" $cc "$@" -c "$src" -o "$out" || { rm -f "$tm"; exit 1; }
  echo "$(basename "$src") optnone-fallback licm-attempt-peak=${pk}KB $(( $(date +%s)-t1 ))s $(tail -1 "$tm")KB" >> "$log"
fi
rm -f "$tm"
