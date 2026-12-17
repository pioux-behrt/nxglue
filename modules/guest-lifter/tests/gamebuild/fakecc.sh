#!/bin/sh
# tests/gamebuild/fakecc.sh: stands in for the compiler: `-c <src> -o <obj>` or `-o <lib> @<rsp>`. SPDX-License-Identifier: MIT
# FAKECC_SLEEP per compile (default 0.1); a source holding FAIL fails like a compiler; FAKECC_PIDS=<dir> records pids;
# -MF <file> gets a make rule naming the source (as clang -MD writes); --version prints one line.
src= out= rsp= id= mods= dep=
[ -n "${FAKECC_ARGS:-}" ] && echo "$*" >> "$FAKECC_ARGS"  # (FAKECC_ARGS=<file>: every call's arguments, one line each)
[ "${1:-}" = --version ] && { echo "fakecc 1"; exit 0; }
while [ $# -gt 0 ]; do
  case "$1" in
    -c) src=$2; shift ;;
    -MF) dep=$2; shift ;;
    -o) out=$2; shift ;;
    @*) rsp=${1#@} ;;
    -DGAMELIB_ID=*) id=${1#-DGAMELIB_ID=} ;;
    -DGAMELIB_MODULES=*) mods=${1#-DGAMELIB_MODULES=} ;;
  esac
  shift
done
[ -n "$FAKECC_PIDS" ] && echo $$ > "$FAKECC_PIDS/$$"
sleep "${FAKECC_SLEEP:-0.1}"
if [ -n "$rsp" ]; then
  { echo "lib"; while read -r o; do o=${o#\"}; o=${o%\"}; cat "$o"; done < "$rsp"; } > "$out" || exit 1
  exit 0
fi
grep -q FAIL "$src" && { echo "$src:1:1: error: fake compile error" >&2; exit 1; }
echo "obj $(basename "$src") id=$id mods=$mods sum=$(cksum < "$src" | cut -d" " -f1)" > "$out"
[ -n "$dep" ] && echo "$out: $src" > "$dep"
exit 0
