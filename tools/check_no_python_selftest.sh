#!/bin/sh
# SPDX-License-Identifier: MIT
# Self-test of tools/check-no-python.sh on synthetic bundles.
cd "$(dirname "$0")/.." || exit 1
G=tools/check-no-python.sh; W=$(mktemp -d "${TMPDIR:-/tmp}/nopyst.XXXXXX"); trap "rm -rf $W" EXIT; f=0
t() { exp=$1; shift; out=$("$@" 2>&1); rc=$?; [ "$rc" = "$exp" ] || { echo "FAIL (rc $rc, want $exp): $*"; echo "$out" | head -8; f=1; }; }
mkdir -p $W/clean/bin; printf "#!/bin/sh\nexec taskset -c 4-7 \"\$@\"\n# python3 in a comment\n" > $W/clean/run.sh; echo x > $W/clean/bin/game
t 0 $G $W/clean; t 0 $G --strict $W/clean
mkdir -p $W/lift/lib; echo x > $W/lift/lib/tools.py; echo x > $W/lift/libpython3.12.so
t 1 $G $W/lift; t 0 $G --report $W/lift; t 1 $G --strict $W/lift   # strict by default since P5 (11-25)
mkdir -p $W/fz/gen/_internal; t 1 $G --report $W/fz                                   # a frozen generator: blocking (P3)
mkdir -p $W/gg/glgen; echo x > $W/gg/glgen/gen.py; t 1 $G --report $W/gg              # Python under glgen/: blocking (P3)
mkdir -p $W/gc/glgen; printf "\177ELF" > $W/gc/glgen/glgen; t 0 $G --strict $W/gc   # the C++ glgen: clean
mkdir -p $W/l; printf "#!/bin/sh\npython3 -c \"print(1)\"\n" > $W/l/start.sh
t 1 $G --report $W/l; t 1 $G --strict $W/l
mkdir -p $W/c; printf "xxMEI\014\013\012\013\016xx" > $W/c/exe; printf "\177ELF" | cat - $W/c/exe > $W/c/exe2; rm $W/c/exe
t 1 $G --strict $W/c
(cd $W && tar -czf lift.tgz lift) ; t 0 $G --report $W/lift.tgz; t 1 $G $W/lift.tgz
[ $f = 0 ] && echo "check-no-python selftest: PASS"; exit $f
