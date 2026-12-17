#!/bin/sh
# tests/route/run.sh: tools/route_check.py on synthetic logs (make route-check-test). No game files.
# SPDX-License-Identifier: MIT
d=$(dirname "$0"); rc=0; PY=${PYTHON:-python3}
t() {  # t <want rc> <want word> <args...>
    want=$1 word=$2; shift 2
    o=$($PY -I "$d/../../tools/route_check.py" "$@"); got=$?
    case "$o" in "$word"*) ;; *) got=x;; esac
    if [ "$got" = "$want" ]; then echo "PASS route_check $word $*"; else echo "FAIL route_check want $want $word, got $got: $o"; rc=1; fi
}
t 0 ARRIVED -m "$d/nxtest.ini" -r play "$d/arrived.log"
t 10 FAIL-ROUTE -m "$d/nxtest.ini" -r play "$d/title.log"
t 10 FAIL-ROUTE -m "$d/nxtest.ini" -r stress "$d/late.log"
t 10 FAIL-ROUTE -m "$d/nxtest.ini" -r play "$d/failed.log"
t 0 NO-ROUTE -m "$d/nxtest.ini" -r later "$d/title.log"
t 0 NO-ROUTE -m "$d/nxtest.ini" -r absent "$d/title.log"
t 0 ARRIVED --arrive 'log:^\[warp\] scene changed: .* ok$' --by 3000 "$d/arrived.log"
t 2 USAGE --arrive 'hash:2400:x.hash' "$d/arrived.log"
[ $rc = 0 ] && echo "route-check-test: ok"
exit $rc
